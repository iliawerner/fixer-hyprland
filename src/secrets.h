#pragma once

#include <QProcessEnvironment>
#include <QString>

#include <optional>

#include "process.h"
#include "result.h"

namespace fixer {

struct SecretLookup {
    enum class Source { None, Environment, Keyring };
    Source source = Source::None;
    QString key;                 // empty when the source is None
    // Set when the keyring could not be asked at all (no Secret Service,
    // locked and not unlocked in time, secret-tool missing). "There is no key
    // stored" is not an error: that is Source::None without one.
    std::optional<Error> error;
};

// Where the Gemini API key lives. The key exists in memory, in the keyring
// and in an HTTP header: never in a file Fixer writes, a log, a history entry
// or a command line.
class SecretStore {
public:
    virtual ~SecretStore() = default;

    virtual SecretLookup lookup() = 0;
    virtual VoidResult store(const QString &key) = 0;
    virtual VoidResult clear() = 0;
};

// The system keyring through `secret-tool` (libsecret), under the attributes
// app=fixer provider=gemini and the label "Fixer Gemini API key". The key goes
// to `secret-tool store` on stdin.
//
// GEMINI_API_KEY in the environment, when set and not empty, wins over the
// keyring: it is the documented way to run without a keyring, and lookup()
// then answers without starting any program. store() and clear() always act on
// the keyring.
class KeyringSecretStore final : public SecretStore {
public:
    explicit KeyringSecretStore(ProcessRunner &runner,
                                const QProcessEnvironment &environment = QProcessEnvironment::systemEnvironment(),
                                QString secretTool = "secret-tool");

    SecretLookup lookup() override;
    VoidResult store(const QString &key) override;
    VoidResult clear() override;

private:
    ProcessRunner &m_runner;
    QProcessEnvironment m_environment;
    QString m_secretTool;
};

} // namespace fixer
