#include "secrets.h"

#include <QChar>

#include <utility>

#include "config.h"
#include "textutil.h"

namespace fixer {

namespace {

constexpr int maxReasonChars = 160;

// The attributes every secret-tool call names, so lookup, store and clear
// always address the same item.
const QStringList itemAttributes{"app", "fixer", "provider", "gemini"};

// Why secret-tool gave no usable answer, in words a person can act on. Empty
// when the result is a plain answer (found or not found).
QString failureReason(const ProcessResult &result) {
    if (!result.started)
        return "secret-tool is not installed";
    if (result.timedOut)
        return "the keyring did not answer";
    const QString errorText = QString::fromUtf8(result.errorOutput).trimmed();
    if (!errorText.isEmpty())
        return errorText;
    if (result.exitCode != 0 && result.exitCode != 1)
        return QString("secret-tool exited with code %1").arg(result.exitCode);
    return {};
}

// Why store or clear did not succeed. Unlike a lookup, exit code 1 is a
// failure here too, so it needs a reason even with nothing on stderr.
QString commandFailureReason(const ProcessResult &result) {
    const QString reason = failureReason(result);
    return reason.isEmpty() ? QString("secret-tool exited with code %1").arg(result.exitCode) : reason;
}

// "<what failed>: <reason>." The reason came from a tool, so it is reduced to
// one bounded line; the period is added unless the tool already ended with one.
Error keyringError(const QString &what, const QString &reason) {
    const QString line = singleLine(reason, maxReasonChars);
    QString message = what + ": " + line;
    if (!message.endsWith('.'))
        message += '.';
    return Error{ErrorCode::Keyring, message, line};
}

// A key is one token as Google issues it. Whitespace or control characters
// mean a paste went wrong, and a newline would end the secret on stdin early.
bool isPlausibleKey(const QString &key) {
    if (key.isEmpty())
        return false;
    for (const QChar character : key) {
        if (character.isSpace() || character.category() == QChar::Other_Control)
            return false;
    }
    return true;
}

// secret-tool prints the secret followed by one line break; the key itself
// never ends in one.
QString keyFromOutput(const QByteArray &output) {
    QByteArray bytes = output;
    if (bytes.endsWith('\n'))
        bytes.chop(1);
    return QString::fromUtf8(bytes);
}

} // namespace

KeyringSecretStore::KeyringSecretStore(ProcessRunner &runner, const QProcessEnvironment &environment,
                                       QString secretTool)
    : m_runner(runner), m_environment(environment), m_secretTool(std::move(secretTool)) {}

SecretLookup KeyringSecretStore::lookup() {
    // The environment wins and costs nothing: no program is started, which is
    // also what makes a session without a keyring work.
    const QString fromEnvironment = m_environment.value("GEMINI_API_KEY");
    if (!fromEnvironment.isEmpty())
        return SecretLookup{SecretLookup::Source::Environment, fromEnvironment, std::nullopt};

    ProcessSpec spec;
    spec.program = m_secretTool;
    spec.arguments = QStringList{"lookup"} + itemAttributes;
    spec.timeoutMs = timing::keyringTimeoutMs;
    const ProcessResult result = m_runner.run(spec);

    const QString reason = failureReason(result);
    if (!reason.isEmpty())
        return SecretLookup{SecretLookup::Source::None, {},
                            keyringError("Fixer could not read the Gemini API key from the keyring", reason)};

    const QString key = result.exitCode == 0 ? keyFromOutput(result.output) : QString();
    if (key.isEmpty())
        return SecretLookup{};
    return SecretLookup{SecretLookup::Source::Keyring, key, std::nullopt};
}

VoidResult KeyringSecretStore::store(const QString &key) {
    if (!isPlausibleKey(key))
        return Error{ErrorCode::Usage, "The key is empty or contains spaces.", {}};

    // The label is one argument; the key travels on stdin only, because any
    // process of the user can read another's command line.
    ProcessSpec spec;
    spec.program = m_secretTool;
    spec.arguments = QStringList{"store", "--label=Fixer Gemini API key"} + itemAttributes;
    spec.input = key.toUtf8();
    spec.timeoutMs = timing::keyringTimeoutMs;
    const ProcessResult result = m_runner.run(spec);

    if (result.succeeded())
        return success();
    return keyringError("Fixer could not store the Gemini API key in the keyring", commandFailureReason(result));
}

VoidResult KeyringSecretStore::clear() {
    ProcessSpec spec;
    spec.program = m_secretTool;
    spec.arguments = QStringList{"clear"} + itemAttributes;
    spec.timeoutMs = timing::keyringTimeoutMs;
    const ProcessResult result = m_runner.run(spec);

    if (result.succeeded())
        return success();
    return keyringError("Fixer could not remove the Gemini API key from the keyring", commandFailureReason(result));
}

} // namespace fixer
