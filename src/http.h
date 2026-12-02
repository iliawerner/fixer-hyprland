#pragma once

#include <QByteArray>
#include <QList>
#include <QPair>
#include <QString>
#include <QUrl>

#include "cancel.h"

namespace fixer {

struct HttpRequest {
    QByteArray method = "POST";   // "POST" or "GET"
    QUrl url;
    QList<QPair<QByteArray, QByteArray>> headers;
    QByteArray body;
    int timeoutMs = 30000;        // for the whole exchange
};

struct HttpResponse {
    enum class Failure {
        None,      // an HTTP answer arrived, whatever its status
        Network,   // no connection, DNS, TLS
        Timeout,
        Cancelled,
    };
    Failure failure = Failure::None;
    int status = 0;               // the HTTP status when failure is None
    QByteArray body;
    QString errorText;            // the transport's own description of a failure
};

// One blocking HTTP exchange. Redirects are never followed and nothing is
// retried. The call returns early with Cancelled when the token is cancelled.
class HttpTransport {
public:
    virtual ~HttpTransport() = default;
    virtual HttpResponse send(const HttpRequest &request, const CancelToken *cancel) = 0;
};

// QNetworkAccessManager behind a local event loop. Needs a QCoreApplication.
class QtHttpTransport final : public HttpTransport {
public:
    HttpResponse send(const HttpRequest &request, const CancelToken *cancel) override;
};

} // namespace fixer
