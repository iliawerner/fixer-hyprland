#include "http.h"

#include <QEventLoop>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>

namespace fixer {

namespace {

// How the exchange ended, as seen by our own timer and the token. The reply's
// error code cannot tell these apart: abort() reports the same
// OperationCanceledError for both.
struct Ending {
    bool timedOut = false;
    bool cancelled = false;
};

HttpResponse cancelledResponse() {
    HttpResponse response;
    response.failure = HttpResponse::Failure::Cancelled;
    response.errorText = "The request was cancelled.";
    return response;
}

HttpResponse timeoutResponse(int timeoutMs) {
    HttpResponse response;
    response.failure = HttpResponse::Failure::Timeout;
    response.errorText = QString("No answer within %1 ms.").arg(timeoutMs);
    return response;
}

QNetworkRequest makeNetworkRequest(const HttpRequest &request) {
    QNetworkRequest networkRequest(request.url);
    for (const auto &header : request.headers)
        networkRequest.setRawHeader(header.first, header.second);
    // A redirect would carry the key header to whatever host the answer names,
    // so a 3xx comes back as its status instead of being followed.
    networkRequest.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                                QNetworkRequest::ManualRedirectPolicy);
    networkRequest.setTransferTimeout(request.timeoutMs);
    return networkRequest;
}

QNetworkReply *startReply(QNetworkAccessManager &manager, const QNetworkRequest &networkRequest,
                          const HttpRequest &request) {
    if (request.method == "GET")
        return manager.get(networkRequest);
    if (request.method == "POST")
        return manager.post(networkRequest, request.body);
    return manager.sendCustomRequest(networkRequest, request.method, request.body);
}

HttpResponse responseFromReply(QNetworkReply *reply, const Ending &ending, int timeoutMs) {
    // Our own endings come first: a reply aborted halfway may already carry a
    // status from its headers, but its body is not a complete answer.
    if (ending.cancelled)
        return cancelledResponse();
    if (ending.timedOut)
        return timeoutResponse(timeoutMs);

    HttpResponse response;
    const QVariant status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute);
    if (status.isValid()) {
        // Qt reports a 4xx or 5xx as an error too, but for the caller it is an
        // answer like any other: the status and body say what went wrong.
        response.status = status.toInt();
        response.body = reply->readAll();
        return response;
    }
    // Nothing but the transfer timeout aborts a reply we did not abort
    // ourselves, so a cancelled operation without our flags is a timeout too.
    if (reply->error() == QNetworkReply::OperationCanceledError)
        return timeoutResponse(timeoutMs);
    response.failure = HttpResponse::Failure::Network;
    response.errorText = reply->errorString();
    return response;
}

} // namespace

HttpResponse QtHttpTransport::send(const HttpRequest &request, const CancelToken *cancel) {
    if (cancel && cancel->isCancelled())
        return cancelledResponse();

    // Declared before the manager so that the lambdas, whose connections end
    // with the reply (a child of the manager), never outlive what they touch.
    Ending ending;
    QEventLoop loop;
    QNetworkAccessManager manager;
    QNetworkReply *reply = startReply(manager, makeNetworkRequest(request), request);

    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);

    // The transfer timeout only counts silence; this timer bounds the whole
    // exchange, so a server that trickles bytes cannot hold the run forever.
    QTimer deadline;
    deadline.setSingleShot(true);
    QObject::connect(&deadline, &QTimer::timeout, reply, [&ending, reply] {
        ending.timedOut = true;
        reply->abort();
    });

    if (cancel) {
        QObject::connect(cancel, &CancelToken::cancelled, reply, [&ending, reply] {
            ending.cancelled = true;
            reply->abort();
        });
        // The token may have been cancelled between the first look and the
        // connection, in which case its signal has already gone by.
        if (cancel->isCancelled()) {
            ending.cancelled = true;
            reply->abort();
        }
    }

    if (!reply->isFinished()) {
        deadline.start(request.timeoutMs);
        loop.exec();
    }
    deadline.stop();
    return responseFromReply(reply, ending, request.timeoutMs);
}

} // namespace fixer
