#include "gemini.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>

#include <optional>

#include "config.h"
#include "textutil.h"

namespace fixer {

namespace {

// Text that came from the server is cut to this many code points before it
// becomes part of a message or a detail.
constexpr int serverTextLimit = 300;
// A transport's own description is shorter: it is one clause of a sentence.
constexpr int transportTextLimit = 160;
// An invalid model id comes from a file the user edits; it is bounded so a
// broken file cannot produce a message of any length.
constexpr int modelIdLimit = 100;

const char *const unreadableMessage = "The Gemini response could not be read.";
const char *const incompleteMessage =
    "Gemini returned an incomplete response. The partial result is in history.";

// The base URL without a trailing slash, so that the paths below can be
// appended whether or not the configured base ends in one.
QString baseText(const QUrl &baseUrl) {
    QString base = baseUrl.toString(QUrl::FullyEncoded);
    while (base.endsWith('/'))
        base.chop(1);
    return base;
}

// A sentence must end with a period, but a server's own message often already
// does, and "..." would look like a mistake.
QString asSentence(QString text) {
    if (!text.endsWith('.') && !text.endsWith('!') && !text.endsWith('?'))
        text += '.';
    return text;
}

QString withoutTrailingPeriods(QString text) {
    while (text.endsWith('.'))
        text.chop(1);
    return text;
}

Error unreadableError() {
    return Error{ErrorCode::EmptyAnswer, unreadableMessage, {}};
}

// The error for an exchange that did not produce an HTTP answer, or nothing
// when it did. Shared by generate() and listModels().
std::optional<Error> transportError(const HttpResponse &response) {
    switch (response.failure) {
    case HttpResponse::Failure::None:
        return std::nullopt;
    case HttpResponse::Failure::Timeout:
        return Error{ErrorCode::Timeout, "Gemini did not answer in 30 seconds.", {}};
    case HttpResponse::Failure::Network: {
        QString reason = withoutTrailingPeriods(singleLine(response.errorText, transportTextLimit));
        if (reason.isEmpty())
            reason = "unknown network error";
        return Error{ErrorCode::Network, "Could not reach Gemini: " + reason + ".",
                     singleLine(response.errorText, serverTextLimit)};
    }
    case HttpResponse::Failure::Cancelled:
        return Error{ErrorCode::Cancelled, "The request was cancelled.", {}};
    }
    return Error{ErrorCode::Internal, "The HTTP exchange ended in an unknown way.", {}};
}

// `error.message` of a JSON error body, empty when the body is not one.
QString jsonErrorMessage(const QByteArray &body) {
    const QJsonDocument document = QJsonDocument::fromJson(body);
    if (!document.isObject())
        return {};
    const QJsonValue error = document.object().value("error");
    if (!error.isObject())
        return {};
    return error.toObject().value("message").toString();
}

Error httpError(const HttpResponse &response) {
    QString reason = singleLine(jsonErrorMessage(response.body), serverTextLimit);
    if (reason.isEmpty())
        reason = singleLine(QString::fromUtf8(response.body), serverTextLimit);
    if (reason.isEmpty())
        reason = "empty response";
    return Error{ErrorCode::Http,
                 asSentence(QString("HTTP %1: %2").arg(response.status).arg(reason)),
                 QString::number(response.status)};
}

std::optional<QJsonObject> parseObject(const QByteArray &body) {
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(body, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject())
        return std::nullopt;
    return document.object();
}

GenerateResult failed(Error error, const QString &finishReason = {}) {
    GenerateResult result;
    result.kind = GenerateResult::Kind::Failed;
    result.finishReason = finishReason;
    result.error = std::move(error);
    return result;
}

// The text parts of a candidate joined without a separator; parts that carry
// no text (a function call, an image) are skipped.
QString joinedText(const QJsonObject &candidate) {
    QString text;
    const QJsonArray parts = candidate.value("content").toObject().value("parts").toArray();
    for (const QJsonValue &part : parts) {
        const QJsonValue partText = part.toObject().value("text");
        if (partText.isString())
            text += partText.toString();
    }
    return text;
}

GenerateResult resultFromCandidate(const QJsonObject &candidate) {
    const QString finishReason = candidate.value("finishReason").toString();
    const QString text = joinedText(candidate);
    if (text.isEmpty()) {
        const QString reason = finishReason.isEmpty() ? QString("no text returned")
                                                      : singleLine(finishReason, serverTextLimit);
        return failed(Error{ErrorCode::EmptyAnswer, "Gemini returned no text (" + reason + ").", {}},
                      finishReason);
    }
    GenerateResult result;
    result.text = text;
    result.finishReason = finishReason;
    if (finishReason.isEmpty() || finishReason == "STOP") {
        result.kind = GenerateResult::Kind::Success;
        return result;
    }
    result.kind = GenerateResult::Kind::Incomplete;
    result.error = Error{ErrorCode::Incomplete, incompleteMessage, singleLine(finishReason, serverTextLimit)};
    return result;
}

// The rows of the answer table that follow a 200, in the order the table
// gives them.
GenerateResult resultFromAnswer(const QJsonObject &root) {
    const QJsonValue candidatesValue = root.value("candidates");
    if (!candidatesValue.isUndefined() && !candidatesValue.isArray())
        return failed(unreadableError());
    const QJsonArray candidates = candidatesValue.toArray();

    const QString blockReason = root.value("promptFeedback").toObject().value("blockReason").toString();
    if (!blockReason.isEmpty() && candidates.isEmpty())
        return failed(Error{ErrorCode::EmptyAnswer,
                            "Gemini returned no text (blocked: " + singleLine(blockReason, serverTextLimit) + ").",
                            {}});

    if (candidates.isEmpty() || !candidates.first().isObject())
        return failed(unreadableError());
    return resultFromCandidate(candidates.first().toObject());
}

} // namespace

GeminiClient::GeminiClient(HttpTransport &transport, QUrl baseUrl)
    : m_transport(transport), m_baseUrl(std::move(baseUrl)) {}

GenerateResult GeminiClient::generate(const GenerateRequest &request, const CancelToken *cancel) {
    if (!isValidModelId(request.model))
        return failed(Error{ErrorCode::InvalidModel,
                            "Invalid model id: \"" + singleLine(request.model, modelIdLimit) + "\".", {}});

    HttpRequest httpRequest;
    httpRequest.method = "POST";
    httpRequest.url = QUrl(baseText(m_baseUrl) + "/v1beta/" + request.model + ":generateContent");
    httpRequest.headers = {
        {"x-goog-api-key", request.apiKey.toUtf8()},
        {"Content-Type", "application/json"},
    };
    httpRequest.body = generateBody(request.prompt);
    httpRequest.timeoutMs = timing::requestTimeoutMs;
    return parseGenerateResponse(m_transport.send(httpRequest, cancel));
}

Result<QStringList> GeminiClient::listModels(const QString &apiKey, const CancelToken *cancel) {
    HttpRequest httpRequest;
    httpRequest.method = "GET";
    httpRequest.url = QUrl(baseText(m_baseUrl) + "/v1beta/models?pageSize=1000");
    httpRequest.headers = {{"x-goog-api-key", apiKey.toUtf8()}};
    httpRequest.timeoutMs = timing::requestTimeoutMs;
    return parseModelsResponse(m_transport.send(httpRequest, cancel));
}

QUrl GeminiClient::defaultBaseUrl() {
    return QUrl("https://generativelanguage.googleapis.com");
}

QUrl GeminiClient::baseUrlFromEnvironment(const QProcessEnvironment &environment) {
    const QString value = environment.value("FIXER_GEMINI_BASE_URL");
    if (value.isEmpty())
        return defaultBaseUrl();
    const QUrl url(value, QUrl::StrictMode);
    const QString scheme = url.scheme().toLower();
    const QString host = url.host();
    const bool web = scheme == "http" || scheme == "https";
    const bool local = host == "127.0.0.1" || host == "::1" || host == "localhost";
    if (!url.isValid() || !web || !local)
        return defaultBaseUrl();
    return url;
}

QByteArray GeminiClient::generateBody(const QString &prompt) {
    // QJsonObject keeps its keys sorted, and "contents" sorts before
    // "generationConfig", so the bytes match the Mac version's request.
    const QJsonObject part{{"text", prompt}};
    const QJsonObject content{{"parts", QJsonArray{part}}};
    const QJsonObject generationConfig{{"responseModalities", QJsonArray{"TEXT"}}};
    const QJsonObject body{
        {"contents", QJsonArray{content}},
        {"generationConfig", generationConfig},
    };
    return QJsonDocument(body).toJson(QJsonDocument::Compact);
}

GenerateResult GeminiClient::parseGenerateResponse(const HttpResponse &response) {
    if (const std::optional<Error> error = transportError(response)) {
        if (error->code == ErrorCode::Cancelled) {
            GenerateResult result;
            result.kind = GenerateResult::Kind::Cancelled;
            result.error = *error;
            return result;
        }
        return failed(*error);
    }
    if (response.status != 200)
        return failed(httpError(response));
    const std::optional<QJsonObject> root = parseObject(response.body);
    if (!root)
        return failed(unreadableError());
    return resultFromAnswer(*root);
}

Result<QStringList> GeminiClient::parseModelsResponse(const HttpResponse &response) {
    if (const std::optional<Error> error = transportError(response))
        return *error;
    if (response.status != 200)
        return httpError(response);
    const std::optional<QJsonObject> root = parseObject(response.body);
    if (!root || !root->value("models").isArray())
        return unreadableError();
    QStringList names;
    const QJsonArray models = root->value("models").toArray();
    for (const QJsonValue &model : models) {
        const QString name = model.toObject().value("name").toString();
        if (!name.isEmpty())
            names << name;
    }
    return names;
}

} // namespace fixer
