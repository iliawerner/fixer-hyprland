#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcessEnvironment>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>
#include <QTimer>

#include <utility>

#include "clock.h"
#include "fakes.h"
#include "gemini.h"
#include "http.h"
#include "textutil.h"

using namespace fixer;

namespace {

const QString testKey = "test-key-not-real-123";
const QString testModel = "models/gemini-3.6-flash";

// A transport that records what it was asked to send and answers with a
// prepared response, so the client is tested without any socket.
class ScriptedTransport final : public HttpTransport {
public:
    HttpResponse answer;
    QList<HttpRequest> requests;
    QList<const CancelToken *> tokens;

    HttpResponse send(const HttpRequest &request, const CancelToken *cancel) override {
        requests << request;
        tokens << cancel;
        return answer;
    }
};

HttpResponse ok(const QByteArray &body) {
    HttpResponse response;
    response.status = 200;
    response.body = body;
    return response;
}

HttpResponse withStatus(int status, const QByteArray &body) {
    HttpResponse response;
    response.status = status;
    response.body = body;
    return response;
}

HttpResponse failure(HttpResponse::Failure kind, const QString &errorText = {}) {
    HttpResponse response;
    response.failure = kind;
    response.errorText = errorText;
    return response;
}

QByteArray headerValue(const HttpRequest &request, const QByteArray &name) {
    for (const auto &header : request.headers) {
        if (header.first.compare(name, Qt::CaseInsensitive) == 0)
            return header.second;
    }
    return {};
}

// One local HTTP server on 127.0.0.1 for the real transport. It answers each
// complete request with `reply`, or never answers when `reply` is empty. It
// runs on the test's thread: the transport's local event loop drives it.
class LocalHttpServer {
public:
    explicit LocalHttpServer(QByteArray reply = {}) : m_reply(std::move(reply)) {
        m_server.listen(QHostAddress::LocalHost, 0);
        QObject::connect(&m_server, &QTcpServer::newConnection, &m_server, [this] { acceptAll(); });
    }

    bool listening() const { return m_server.isListening(); }
    QUrl url(const QString &path) const {
        return QUrl(QString("http://127.0.0.1:%1%2").arg(m_server.serverPort()).arg(path));
    }
    quint16 port() const { return m_server.serverPort(); }

    int connections = 0;
    QByteArray received;   // everything every client sent, in order

private:
    void acceptAll() {
        while (QTcpSocket *socket = m_server.nextPendingConnection()) {
            ++connections;
            auto *buffer = new QByteArray;
            QObject::connect(socket, &QObject::destroyed, [buffer] { delete buffer; });
            QObject::connect(socket, &QTcpSocket::readyRead, socket, [this, socket, buffer] {
                const QByteArray data = socket->readAll();
                received += data;
                const bool wasComplete = isComplete(*buffer);
                *buffer += data;
                if (!m_reply.isEmpty() && !wasComplete && isComplete(*buffer)) {
                    socket->write(m_reply);
                    socket->disconnectFromHost();
                }
            });
        }
    }

    // A request is complete once its headers and Content-Length bytes of body
    // have arrived.
    static bool isComplete(const QByteArray &request) {
        const qsizetype headerEnd = request.indexOf("\r\n\r\n");
        if (headerEnd < 0)
            return false;
        qsizetype length = 0;
        const QList<QByteArray> lines = request.left(headerEnd).split('\n');
        for (const QByteArray &line : lines) {
            const QByteArray trimmed = line.trimmed();
            if (trimmed.toLower().startsWith("content-length:"))
                length = trimmed.mid(15).trimmed().toLongLong();
        }
        return request.size() >= headerEnd + 4 + length;
    }

    QTcpServer m_server;
    QByteArray m_reply;
};

QByteArray rawReply(const QByteArray &statusLine, const QByteArray &body,
                    const QByteArray &extraHeaders = {}) {
    return "HTTP/1.1 " + statusLine + "\r\n" + extraHeaders + "Content-Type: text/plain\r\nContent-Length: "
           + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
}

HttpRequest localRequest(const QUrl &url, int timeoutMs = 5000) {
    HttpRequest request;
    request.url = url;
    request.timeoutMs = timeoutMs;
    return request;
}

QProcessEnvironment environmentWithBase(const QString &value) {
    QProcessEnvironment environment;
    environment.insert("FIXER_GEMINI_BASE_URL", value);
    return environment;
}

} // namespace

class GeminiTests : public QObject {
    Q_OBJECT

private slots:
    // The request body.

    void generateBodyIsTheMacRequestWithThePromptPreserved() {
        const QString prompt = QString::fromUtf8("Say \"hi\"\nПривет, мир 👋 {text}\tend");
        const QByteArray expected = QByteArray("{\"contents\":[{\"parts\":[{\"text\":\"")
                                    + QString::fromUtf8("Say \\\"hi\\\"\\nПривет, мир 👋 {text}\\tend").toUtf8()
                                    + "\"}]}],\"generationConfig\":{\"responseModalities\":[\"TEXT\"]}}";
        const QByteArray body = GeminiClient::generateBody(prompt);
        QCOMPARE(body, expected);
        const QJsonObject parsed = QJsonDocument::fromJson(body).object();
        const QString roundTrip = parsed.value("contents").toArray().first().toObject().value("parts")
                                      .toArray().first().toObject().value("text").toString();
        QCOMPARE(roundTrip, prompt);
    }

    void generateBodyKeepsAnEmptyPrompt() {
        QCOMPARE(GeminiClient::generateBody(QString()),
                 QByteArray("{\"contents\":[{\"parts\":[{\"text\":\"\"}]}],\"generationConfig\":{\"responseModalities\":[\"TEXT\"]}}"));
    }

    // The answer table, in its order.

    void answerWithStopIsSuccessWithTheText() {
        const GenerateResult result = GeminiClient::parseGenerateResponse(ok(
            "{\"candidates\":[{\"content\":{\"parts\":[{\"text\":\"Fixed text.\"}]},\"finishReason\":\"STOP\"}]}"));
        QCOMPARE(result.kind, GenerateResult::Kind::Success);
        QCOMPARE(result.text, QString("Fixed text."));
        QCOMPARE(result.finishReason, QString("STOP"));
    }

    void severalPartsAreJoinedWithoutSeparator() {
        const GenerateResult result = GeminiClient::parseGenerateResponse(ok(
            "{\"candidates\":[{\"content\":{\"parts\":[{\"text\":\"One \"},{\"text\":\"two\\n\"},{\"text\":\"three\"}]},\"finishReason\":\"STOP\"}]}"));
        QCOMPARE(result.kind, GenerateResult::Kind::Success);
        QCOMPARE(result.text, QString("One two\nthree"));
    }

    void partsWithoutTextAreSkipped() {
        const GenerateResult result = GeminiClient::parseGenerateResponse(ok(
            "{\"candidates\":[{\"content\":{\"parts\":[{\"thought\":true},{\"text\":\"A\"},{\"inlineData\":{}},{\"text\":\"B\"}]}}]}"));
        QCOMPARE(result.kind, GenerateResult::Kind::Success);
        QCOMPARE(result.text, QString("AB"));
    }

    void answerTextIsNotTrimmed() {
        const GenerateResult result = GeminiClient::parseGenerateResponse(ok(
            "{\"candidates\":[{\"content\":{\"parts\":[{\"text\":\"  spaced \\n\"}]},\"finishReason\":\"STOP\"}]}"));
        QCOMPARE(result.text, QString("  spaced \n"));
    }

    void absentFinishReasonIsSuccess() {
        const GenerateResult result = GeminiClient::parseGenerateResponse(ok(
            "{\"candidates\":[{\"content\":{\"parts\":[{\"text\":\"Done\"}]}}]}"));
        QCOMPARE(result.kind, GenerateResult::Kind::Success);
        QCOMPARE(result.text, QString("Done"));
        QVERIFY(result.finishReason.isEmpty());
    }

    void otherFinishReasonIsIncompleteWithThePartialText_data() {
        QTest::addColumn<QString>("reason");
        QTest::newRow("max tokens") << "MAX_TOKENS";
        QTest::newRow("safety") << "SAFETY";
        QTest::newRow("recitation") << "RECITATION";
        QTest::newRow("other") << "OTHER";
    }

    void otherFinishReasonIsIncompleteWithThePartialText() {
        QFETCH(QString, reason);
        const QByteArray body = "{\"candidates\":[{\"content\":{\"parts\":[{\"text\":\"Partial ans\"}]},\"finishReason\":\""
                                + reason.toUtf8() + "\"}]}";
        const GenerateResult result = GeminiClient::parseGenerateResponse(ok(body));
        QCOMPARE(result.kind, GenerateResult::Kind::Incomplete);
        QCOMPARE(result.text, QString("Partial ans"));
        QCOMPARE(result.finishReason, reason);
        QCOMPARE(result.error.code, ErrorCode::Incomplete);
        QCOMPARE(result.error.message,
                 QString("Gemini returned an incomplete response. The partial result is in history."));
        QVERIFY(!result.error.message.contains("Partial"));
    }

    void blockedPromptNamesTheReason() {
        const GenerateResult result = GeminiClient::parseGenerateResponse(ok(
            "{\"promptFeedback\":{\"blockReason\":\"PROHIBITED_CONTENT\"}}"));
        QCOMPARE(result.kind, GenerateResult::Kind::Failed);
        QCOMPARE(result.error.code, ErrorCode::EmptyAnswer);
        QCOMPARE(result.error.message, QString("Gemini returned no text (blocked: PROHIBITED_CONTENT)."));
    }

    void blockedPromptWithEmptyCandidatesNamesTheReason() {
        const GenerateResult result = GeminiClient::parseGenerateResponse(ok(
            "{\"candidates\":[],\"promptFeedback\":{\"blockReason\":\"SAFETY\"}}"));
        QCOMPARE(result.error.code, ErrorCode::EmptyAnswer);
        QCOMPARE(result.error.message, QString("Gemini returned no text (blocked: SAFETY)."));
    }

    void blockReasonFromServerIsMadeOneLine() {
        const GenerateResult result = GeminiClient::parseGenerateResponse(ok(
            "{\"promptFeedback\":{\"blockReason\":\"BAD\\nREASON\"}}"));
        QCOMPARE(result.error.message, QString("Gemini returned no text (blocked: BAD REASON)."));
    }

    void noCandidatesCannotBeRead() {
        const GenerateResult result = GeminiClient::parseGenerateResponse(ok("{\"usageMetadata\":{}}"));
        QCOMPARE(result.kind, GenerateResult::Kind::Failed);
        QCOMPARE(result.error.code, ErrorCode::EmptyAnswer);
        QCOMPARE(result.error.message, QString("The Gemini response could not be read."));
    }

    void emptyCandidatesCannotBeRead() {
        const GenerateResult result = GeminiClient::parseGenerateResponse(ok("{\"candidates\":[]}"));
        QCOMPARE(result.error.code, ErrorCode::EmptyAnswer);
        QCOMPARE(result.error.message, QString("The Gemini response could not be read."));
    }

    void candidatesThatAreNotAnArrayCannotBeRead() {
        const GenerateResult result = GeminiClient::parseGenerateResponse(ok("{\"candidates\":\"x\"}"));
        QCOMPARE(result.error.code, ErrorCode::EmptyAnswer);
        QCOMPARE(result.error.message, QString("The Gemini response could not be read."));
    }

    void emptyTextWithFinishReasonNamesIt() {
        const GenerateResult result = GeminiClient::parseGenerateResponse(ok(
            "{\"candidates\":[{\"content\":{\"parts\":[{\"text\":\"\"}]},\"finishReason\":\"SAFETY\"}]}"));
        QCOMPARE(result.kind, GenerateResult::Kind::Failed);
        QCOMPARE(result.error.code, ErrorCode::EmptyAnswer);
        QCOMPARE(result.error.message, QString("Gemini returned no text (SAFETY)."));
    }

    void emptyTextWithoutFinishReasonSaysNoTextReturned() {
        const GenerateResult result = GeminiClient::parseGenerateResponse(ok(
            "{\"candidates\":[{\"content\":{\"parts\":[]}}]}"));
        QCOMPARE(result.error.code, ErrorCode::EmptyAnswer);
        QCOMPARE(result.error.message, QString("Gemini returned no text (no text returned)."));
    }

    void candidateWithoutContentHasNoText() {
        const GenerateResult result = GeminiClient::parseGenerateResponse(ok(
            "{\"candidates\":[{\"finishReason\":\"STOP\"}]}"));
        QCOMPARE(result.error.code, ErrorCode::EmptyAnswer);
        QCOMPARE(result.error.message, QString("Gemini returned no text (STOP)."));
    }

    void nonJsonOkBodyCannotBeRead() {
        const GenerateResult result = GeminiClient::parseGenerateResponse(ok("<html>not json</html>"));
        QCOMPARE(result.kind, GenerateResult::Kind::Failed);
        QCOMPARE(result.error.code, ErrorCode::EmptyAnswer);
        QCOMPARE(result.error.message, QString("The Gemini response could not be read."));
    }

    void jsonArrayOkBodyCannotBeRead() {
        const GenerateResult result = GeminiClient::parseGenerateResponse(ok("[1,2]"));
        QCOMPARE(result.error.message, QString("The Gemini response could not be read."));
    }

    void badRequestCarriesErrorMessageAndStatus() {
        const GenerateResult result = GeminiClient::parseGenerateResponse(withStatus(400,
            "{\"error\":{\"code\":400,\"message\":\"API key not valid. Please pass a valid API key.\",\"status\":\"INVALID_ARGUMENT\"}}"));
        QCOMPARE(result.kind, GenerateResult::Kind::Failed);
        QCOMPARE(result.error.code, ErrorCode::Http);
        QCOMPARE(result.error.message, QString("HTTP 400: API key not valid. Please pass a valid API key."));
        QCOMPARE(result.error.detail, QString("400"));
    }

    void errorMessageWithoutPeriodGetsOne() {
        const GenerateResult result = GeminiClient::parseGenerateResponse(withStatus(429,
            "{\"error\":{\"message\":\"Resource has been exhausted\\n(quota)\"}}"));
        QCOMPARE(result.error.message, QString("HTTP 429: Resource has been exhausted (quota)."));
        QCOMPARE(result.error.detail, QString("429"));
    }

    void htmlBadGatewayIsCutToThreeHundredCharacters() {
        const QByteArray html = "<html>\n<body>" + QByteArray(600, 'x') + "</body></html>";
        const GenerateResult result = GeminiClient::parseGenerateResponse(withStatus(502, html));
        QCOMPARE(result.error.code, ErrorCode::Http);
        QCOMPARE(result.error.detail, QString("502"));
        const QString expectedText = singleLine(QString::fromUtf8(html), 300);
        QCOMPARE(codePointCount(expectedText), 300);
        QCOMPARE(result.error.message, "HTTP 502: " + expectedText + ".");
        QVERIFY(!result.error.message.contains('\n'));
    }

    void emptyErrorBodyStillGivesASentence() {
        const GenerateResult result = GeminiClient::parseGenerateResponse(withStatus(503, {}));
        QCOMPARE(result.error.code, ErrorCode::Http);
        QCOMPARE(result.error.message, QString("HTTP 503: empty response."));
    }

    void redirectStatusIsAnHttpError() {
        const GenerateResult result = GeminiClient::parseGenerateResponse(withStatus(302, "moved"));
        QCOMPARE(result.error.code, ErrorCode::Http);
        QCOMPARE(result.error.message, QString("HTTP 302: moved."));
    }

    // Transport failures.

    void transportTimeoutSaysThirtySeconds() {
        const GenerateResult result = GeminiClient::parseGenerateResponse(
            failure(HttpResponse::Failure::Timeout, "No answer within 30000 ms."));
        QCOMPARE(result.kind, GenerateResult::Kind::Failed);
        QCOMPARE(result.error.code, ErrorCode::Timeout);
        QCOMPARE(result.error.message, QString("Gemini did not answer in 30 seconds."));
    }

    void transportNetworkFailureNamesTheTransportError() {
        const GenerateResult result = GeminiClient::parseGenerateResponse(
            failure(HttpResponse::Failure::Network, "Connection\nrefused"));
        QCOMPARE(result.kind, GenerateResult::Kind::Failed);
        QCOMPARE(result.error.code, ErrorCode::Network);
        QCOMPARE(result.error.message, QString("Could not reach Gemini: Connection refused."));
    }

    void longNetworkErrorIsCut() {
        const QString longText(400, 'e');
        const GenerateResult result = GeminiClient::parseGenerateResponse(
            failure(HttpResponse::Failure::Network, longText));
        QCOMPARE(result.error.message, "Could not reach Gemini: " + singleLine(longText, 160) + ".");
    }

    void transportCancelIsCancelled() {
        const GenerateResult result = GeminiClient::parseGenerateResponse(
            failure(HttpResponse::Failure::Cancelled, "The request was cancelled."));
        QCOMPARE(result.kind, GenerateResult::Kind::Cancelled);
        QVERIFY(result.text.isEmpty());
    }

    // The models list.

    void modelsListGivesEveryName() {
        const Result<QStringList> result = GeminiClient::parseModelsResponse(ok(
            "{\"models\":[{\"name\":\"models/gemini-3.6-flash\",\"displayName\":\"Flash\"},{\"name\":\"models/gemini-3.6-pro\"}],\"nextPageToken\":\"\"}"));
        QVERIFY(result.ok());
        QCOMPARE(result.value(), QStringList({"models/gemini-3.6-flash", "models/gemini-3.6-pro"}));
    }

    void emptyModelsListIsAnEmptyList() {
        const Result<QStringList> result = GeminiClient::parseModelsResponse(ok("{\"models\":[]}"));
        QVERIFY(result.ok());
        QVERIFY(result.value().isEmpty());
    }

    void modelsBodyWithoutModelsCannotBeRead() {
        const Result<QStringList> result = GeminiClient::parseModelsResponse(ok("{\"other\":1}"));
        QVERIFY(!result.ok());
        QCOMPARE(result.error().code, ErrorCode::EmptyAnswer);
        QCOMPARE(result.error().message, QString("The Gemini response could not be read."));
    }

    void modelsNonJsonBodyCannotBeRead() {
        const Result<QStringList> result = GeminiClient::parseModelsResponse(ok("nope"));
        QVERIFY(!result.ok());
        QCOMPARE(result.error().code, ErrorCode::EmptyAnswer);
    }

    void modelsForbiddenIsAnHttpError() {
        const Result<QStringList> result = GeminiClient::parseModelsResponse(withStatus(403,
            "{\"error\":{\"message\":\"Permission denied.\"}}"));
        QVERIFY(!result.ok());
        QCOMPARE(result.error().code, ErrorCode::Http);
        QCOMPARE(result.error().message, QString("HTTP 403: Permission denied."));
        QCOMPARE(result.error().detail, QString("403"));
    }

    void modelsTransportFailuresMap() {
        const Result<QStringList> timeout = GeminiClient::parseModelsResponse(failure(HttpResponse::Failure::Timeout));
        QCOMPARE(timeout.error().code, ErrorCode::Timeout);
        QCOMPARE(timeout.error().message, QString("Gemini did not answer in 30 seconds."));
        const Result<QStringList> network = GeminiClient::parseModelsResponse(
            failure(HttpResponse::Failure::Network, "Host not found"));
        QCOMPARE(network.error().code, ErrorCode::Network);
        QCOMPARE(network.error().message, QString("Could not reach Gemini: Host not found."));
        const Result<QStringList> cancelled = GeminiClient::parseModelsResponse(failure(HttpResponse::Failure::Cancelled));
        QCOMPARE(cancelled.error().code, ErrorCode::Cancelled);
    }

    // The base URL.

    void baseUrlDefaultsToGoogle() {
        QCOMPARE(GeminiClient::defaultBaseUrl(), QUrl("https://generativelanguage.googleapis.com"));
        QCOMPARE(GeminiClient::baseUrlFromEnvironment(QProcessEnvironment()), GeminiClient::defaultBaseUrl());
    }

    void baseUrlAcceptsTheThreeLocalHosts_data() {
        QTest::addColumn<QString>("value");
        QTest::newRow("ipv4") << "http://127.0.0.1:8123";
        QTest::newRow("ipv6") << "http://[::1]:8123";
        QTest::newRow("name") << "https://localhost:8443";
    }

    void baseUrlAcceptsTheThreeLocalHosts() {
        QFETCH(QString, value);
        QCOMPARE(GeminiClient::baseUrlFromEnvironment(environmentWithBase(value)), QUrl(value));
    }

    void baseUrlRefusesEverythingElse_data() {
        QTest::addColumn<QString>("value");
        QTest::newRow("outside host") << "https://example.com";
        QTest::newRow("look-alike host") << "http://127.0.0.1.example.com";
        QTest::newRow("not a url") << "not a url at all";
        QTest::newRow("ftp") << "ftp://127.0.0.1/";
        QTest::newRow("no scheme") << "127.0.0.1:8080";
    }

    void baseUrlRefusesEverythingElse() {
        QFETCH(QString, value);
        QCOMPARE(GeminiClient::baseUrlFromEnvironment(environmentWithBase(value)), GeminiClient::defaultBaseUrl());
    }

    // The client over a scripted transport.

    void generateSendsThePostWithKeyInHeaderOnly() {
        ScriptedTransport transport;
        transport.answer = ok("{\"candidates\":[{\"content\":{\"parts\":[{\"text\":\"ok\"}]},\"finishReason\":\"STOP\"}]}");
        GeminiClient client(transport);
        CancelToken token;
        const GenerateResult result = client.generate({testModel, "Fix: \"x\"", testKey}, &token);

        QCOMPARE(result.kind, GenerateResult::Kind::Success);
        QCOMPARE(result.text, QString("ok"));
        QCOMPARE(transport.requests.size(), 1);
        const HttpRequest &request = transport.requests.first();
        QCOMPARE(request.method, QByteArray("POST"));
        QCOMPARE(request.url.toString(),
                 QString("https://generativelanguage.googleapis.com/v1beta/models/gemini-3.6-flash:generateContent"));
        QCOMPARE(headerValue(request, "x-goog-api-key"), testKey.toUtf8());
        QCOMPARE(headerValue(request, "Content-Type"), QByteArray("application/json"));
        QVERIFY(!request.url.toString(QUrl::FullyEncoded).contains(testKey));
        QVERIFY(!request.url.hasQuery());
        QCOMPARE(request.body, GeminiClient::generateBody("Fix: \"x\""));
        QCOMPARE(request.timeoutMs, 30000);
        QCOMPARE(transport.tokens.first(), &token);
    }

    void generateAppendsToABaseWithTrailingSlash() {
        ScriptedTransport transport;
        transport.answer = ok("{}");
        GeminiClient client(transport, QUrl("http://127.0.0.1:8123/"));
        client.generate({testModel, "p", testKey}, nullptr);
        QCOMPARE(transport.requests.first().url.toString(),
                 QString("http://127.0.0.1:8123/v1beta/models/gemini-3.6-flash:generateContent"));
    }

    void invalidModelIdSendsNothing() {
        ScriptedTransport transport;
        GeminiClient client(transport);
        const GenerateResult result = client.generate({"models/gemini flash?key=1", "p", testKey}, nullptr);
        QCOMPARE(result.kind, GenerateResult::Kind::Failed);
        QCOMPARE(result.error.code, ErrorCode::InvalidModel);
        QCOMPARE(result.error.message, QString("Invalid model id: \"models/gemini flash?key=1\"."));
        QVERIFY(transport.requests.isEmpty());
    }

    void emptyModelIdSendsNothing() {
        ScriptedTransport transport;
        GeminiClient client(transport);
        const GenerateResult result = client.generate({QString(), "p", testKey}, nullptr);
        QCOMPARE(result.error.code, ErrorCode::InvalidModel);
        QVERIFY(transport.requests.isEmpty());
    }

    void generateMapsTransportFailures() {
        ScriptedTransport transport;
        GeminiClient client(transport);

        transport.answer = failure(HttpResponse::Failure::Timeout, "No answer within 30000 ms.");
        GenerateResult result = client.generate({testModel, "secret prompt", testKey}, nullptr);
        QCOMPARE(result.kind, GenerateResult::Kind::Failed);
        QCOMPARE(result.error.code, ErrorCode::Timeout);
        QCOMPARE(result.error.message, QString("Gemini did not answer in 30 seconds."));

        transport.answer = failure(HttpResponse::Failure::Network, "Connection refused");
        result = client.generate({testModel, "secret prompt", testKey}, nullptr);
        QCOMPARE(result.error.code, ErrorCode::Network);
        QCOMPARE(result.error.message, QString("Could not reach Gemini: Connection refused."));

        transport.answer = failure(HttpResponse::Failure::Cancelled, "The request was cancelled.");
        result = client.generate({testModel, "secret prompt", testKey}, nullptr);
        QCOMPARE(result.kind, GenerateResult::Kind::Cancelled);
    }

    void errorsNeverCarryThePromptOrTheKey() {
        ScriptedTransport transport;
        GeminiClient client(transport);
        transport.answer = withStatus(400, "{\"error\":{\"message\":\"Bad request.\"}}");
        const GenerateResult result = client.generate({testModel, "secret prompt", testKey}, nullptr);
        QVERIFY(!result.error.message.contains("secret prompt"));
        QVERIFY(!result.error.message.contains(testKey));
        QVERIFY(!result.error.detail.contains(testKey));
    }

    void listModelsSendsTheGetWithKeyInHeaderOnly() {
        ScriptedTransport transport;
        transport.answer = ok("{\"models\":[{\"name\":\"models/a\"},{\"name\":\"models/b\"}]}");
        GeminiClient client(transport, QUrl("http://localhost:9000"));
        const Result<QStringList> result = client.listModels(testKey, nullptr);

        QVERIFY(result.ok());
        QCOMPARE(result.value(), QStringList({"models/a", "models/b"}));
        const HttpRequest &request = transport.requests.first();
        QCOMPARE(request.method, QByteArray("GET"));
        QCOMPARE(request.url.toString(), QString("http://localhost:9000/v1beta/models?pageSize=1000"));
        QCOMPARE(headerValue(request, "x-goog-api-key"), testKey.toUtf8());
        QVERIFY(!request.url.toString(QUrl::FullyEncoded).contains(testKey));
        QVERIFY(request.body.isEmpty());
    }

    // The real transport against a server on 127.0.0.1.

    void transportReturnsOkStatusAndBody() {
        LocalHttpServer server(rawReply("200 OK", "hello body"));
        QVERIFY(server.listening());
        QtHttpTransport transport;
        HttpRequest request = localRequest(server.url("/v1beta/x:generateContent"));
        request.headers = {{"x-goog-api-key", testKey.toUtf8()}, {"Content-Type", "application/json"}};
        request.body = "{\"a\":1}";

        const HttpResponse response = transport.send(request, nullptr);
        QCOMPARE(response.failure, HttpResponse::Failure::None);
        QCOMPARE(response.status, 200);
        QCOMPARE(response.body, QByteArray("hello body"));
        QVERIFY(server.received.startsWith("POST /v1beta/x:generateContent HTTP/1.1\r\n"));
        QVERIFY(server.received.toLower().contains("x-goog-api-key: " + testKey.toUtf8()));
        QVERIFY(server.received.toLower().contains("content-type: application/json"));
        QVERIFY(server.received.endsWith("{\"a\":1}"));
    }

    void transportSendsGet() {
        LocalHttpServer server(rawReply("200 OK", "[]"));
        QtHttpTransport transport;
        HttpRequest request = localRequest(server.url("/v1beta/models?pageSize=1000"));
        request.method = "GET";
        const HttpResponse response = transport.send(request, nullptr);
        QCOMPARE(response.status, 200);
        QVERIFY(server.received.startsWith("GET /v1beta/models?pageSize=1000 HTTP/1.1\r\n"));
    }

    void transportReturnsServerErrorAsStatus() {
        LocalHttpServer server(rawReply("500 Internal Server Error", "oops"));
        QtHttpTransport transport;
        const HttpResponse response = transport.send(localRequest(server.url("/")), nullptr);
        QCOMPARE(response.failure, HttpResponse::Failure::None);
        QCOMPARE(response.status, 500);
        QCOMPARE(response.body, QByteArray("oops"));
    }

    void transportDoesNotFollowRedirects() {
        LocalHttpServer server;
        const QByteArray location = "Location: " + server.url("/elsewhere").toEncoded() + "\r\n";
        LocalHttpServer redirecting(rawReply("302 Found", "moved", location));
        QtHttpTransport transport;
        const HttpResponse response = transport.send(localRequest(redirecting.url("/start")), nullptr);
        QCOMPARE(response.failure, HttpResponse::Failure::None);
        QCOMPARE(response.status, 302);
        QCOMPARE(response.body, QByteArray("moved"));
        QTest::qWait(100);
        QCOMPARE(redirecting.connections, 1);
        QCOMPARE(server.connections, 0);
    }

    void silentServerGivesTimeout() {
        LocalHttpServer server;   // accepts and never answers
        QtHttpTransport transport;
        SystemClock clock;
        const qint64 start = clock.elapsedMs();
        const HttpResponse response = transport.send(localRequest(server.url("/"), 300), nullptr);
        const qint64 elapsed = clock.elapsedMs() - start;
        QCOMPARE(response.failure, HttpResponse::Failure::Timeout);
        QVERIFY2(elapsed < 3000, qPrintable(QString::number(elapsed)));
        QCOMPARE(server.connections, 1);
    }

    void tokenCancelledDuringTheRequestGivesCancelledPromptly() {
        LocalHttpServer server;
        QtHttpTransport transport;
        CancelToken token;
        QTimer::singleShot(100, &token, &CancelToken::cancel);
        SystemClock clock;
        const qint64 start = clock.elapsedMs();
        const HttpResponse response = transport.send(localRequest(server.url("/"), 10000), &token);
        const qint64 elapsed = clock.elapsedMs() - start;
        QCOMPARE(response.failure, HttpResponse::Failure::Cancelled);
        QVERIFY2(elapsed < 2000, qPrintable(QString::number(elapsed)));
    }

    void tokenCancelledBeforehandSendsNothing() {
        LocalHttpServer server(rawReply("200 OK", "x"));
        QtHttpTransport transport;
        CancelToken token;
        token.cancel();
        const HttpResponse response = transport.send(localRequest(server.url("/")), &token);
        QCOMPARE(response.failure, HttpResponse::Failure::Cancelled);
        QTest::qWait(100);
        QCOMPARE(server.connections, 0);
        QVERIFY(server.received.isEmpty());
    }

    void closedPortGivesNetwork() {
        quint16 port = 0;
        {
            QTcpServer probe;
            QVERIFY(probe.listen(QHostAddress::LocalHost, 0));
            port = probe.serverPort();
        }
        QtHttpTransport transport;
        const HttpResponse response =
            transport.send(localRequest(QUrl(QString("http://127.0.0.1:%1/").arg(port))), nullptr);
        QCOMPARE(response.failure, HttpResponse::Failure::Network);
        QVERIFY(!response.errorText.isEmpty());
        QCOMPARE(response.status, 0);
    }

    void clientOverRealTransportReadsTheAnswer() {
        const QByteArray answer =
            QString::fromUtf8("{\"candidates\":[{\"content\":{\"parts\":[{\"text\":\"Привет 👋\"}]},\"finishReason\":\"STOP\"}]}")
                .toUtf8();
        LocalHttpServer server(rawReply("200 OK", answer));
        QtHttpTransport transport;
        GeminiClient client(transport, server.url(QString()));
        const GenerateResult result = client.generate({testModel, "prompt", testKey}, nullptr);
        QCOMPARE(result.kind, GenerateResult::Kind::Success);
        QCOMPARE(result.text, QString::fromUtf8("Привет 👋"));
        QVERIFY(server.received.startsWith("POST /v1beta/models/gemini-3.6-flash:generateContent HTTP/1.1\r\n"));
    }
};

QTEST_GUILESS_MAIN(GeminiTests)
#include "gemini_tests.moc"
