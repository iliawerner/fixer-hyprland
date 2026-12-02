#pragma once

#include <QByteArray>
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>
#include <QUrl>

#include "cancel.h"
#include "http.h"
#include "result.h"

namespace fixer {

struct GenerateRequest {
    QString model;    // "models/gemini-3.6-flash"; must pass isValidModelId()
    QString prompt;
    QString apiKey;
};

struct GenerateResult {
    enum class Kind {
        Success,     // `text` is the whole answer
        Incomplete,  // `text` is a partial answer: finishReason was present and not STOP
        Failed,      // see `error`
        Cancelled,
    };
    Kind kind = Kind::Failed;
    QString text;
    QString finishReason; // as the service spelled it; empty when it gave none
    Error error;          // Failed only
};

// The text model behind an action. One implementation talks to Gemini; tests
// use a fake.
class ModelClient {
public:
    virtual ~ModelClient() = default;

    virtual GenerateResult generate(const GenerateRequest &request, const CancelToken *cancel) = 0;
    // The ids of the models this key may use ("models/…"), for `fixer key check`.
    virtual Result<QStringList> listModels(const QString &apiKey, const CancelToken *cancel) = 0;
};

// Google Gemini, the same request the Mac version makes:
//
//   POST <base>/v1beta/<model>:generateContent
//   x-goog-api-key: <key>            (never in the URL)
//   Content-Type: application/json
//   {"contents":[{"parts":[{"text":<prompt>}]}],"generationConfig":{"responseModalities":["TEXT"]}}
//
// with a 30 second limit, no redirects and no retries. The answer is read as:
//
//   200, text, finishReason STOP or none  Success: the text parts of the first candidate joined
//   200, text, any other finishReason     Incomplete, with the partial text
//   200, no text                      Failed, EmptyAnswer; the message names blockReason or finishReason
//   another status                    Failed, Http; the message carries the status and error.message
//   no answer in time / no network    Failed, Timeout or Network
//
// A model id that fails isValidModelId() is Failed with InvalidModel before
// anything is sent. Error messages never contain the prompt, the answer or
// the key; text taken from the server is passed through singleLine().
class GeminiClient final : public ModelClient {
public:
    explicit GeminiClient(HttpTransport &transport, QUrl baseUrl = defaultBaseUrl());

    GenerateResult generate(const GenerateRequest &request, const CancelToken *cancel) override;
    Result<QStringList> listModels(const QString &apiKey, const CancelToken *cancel) override;

    static QUrl defaultBaseUrl();   // https://generativelanguage.googleapis.com

    // The base URL for this process: FIXER_GEMINI_BASE_URL when it is set and
    // points at this machine (http or https to 127.0.0.1, ::1 or localhost),
    // otherwise the default. The hook exists for the tests' fake server; any
    // other host is ignored so the variable cannot send a key elsewhere.
    static QUrl baseUrlFromEnvironment(
        const QProcessEnvironment &environment = QProcessEnvironment::systemEnvironment());

    // The pure halves, tested without a network.
    static QByteArray generateBody(const QString &prompt);
    static GenerateResult parseGenerateResponse(const HttpResponse &response);
    static Result<QStringList> parseModelsResponse(const HttpResponse &response);

private:
    HttpTransport &m_transport;
    QUrl m_baseUrl;
};

} // namespace fixer
