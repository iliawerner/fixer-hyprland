// The API key store: the environment first, then secret-tool, and the key
// never on a command line.

#include <QProcessEnvironment>
#include <QtTest>

#include "config.h"
#include "fakes.h"
#include "localizer.h"
#include "messages.h"
#include "secrets.h"

using namespace fixer;
using namespace fixer::test;

namespace {

const QString testKey = "AIzaTestKeyNotReal0123456789";
const QStringList attributes{"app", "fixer", "provider", "gemini"};

// An environment without GEMINI_API_KEY, whatever the build machine has.
QProcessEnvironment emptyEnvironment() { return QProcessEnvironment(); }

ProcessResult timedOut() {
    ProcessResult result;
    result.started = true;
    result.timedOut = true;
    return result;
}

} // namespace

class SecretsTests : public QObject {
    Q_OBJECT

private slots:
    void environmentKeyWinsAndStartsNothing() {
        FakeProcessRunner runner;
        QProcessEnvironment environment;
        environment.insert("GEMINI_API_KEY", testKey);
        KeyringSecretStore store(runner, environment);

        const SecretLookup lookup = store.lookup();
        QCOMPARE(lookup.source, SecretLookup::Source::Environment);
        QCOMPARE(lookup.key, testKey);
        QVERIFY(!lookup.error);
        QVERIFY(runner.calls.isEmpty());
    }

    void emptyEnvironmentKeyAsksTheKeyring() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &) { return processOk("from-keyring\n"); };
        QProcessEnvironment environment;
        environment.insert("GEMINI_API_KEY", "");
        KeyringSecretStore store(runner, environment);

        const SecretLookup lookup = store.lookup();
        QCOMPARE(lookup.source, SecretLookup::Source::Keyring);
        QCOMPARE(lookup.key, QString("from-keyring"));
        QCOMPARE(runner.calls.size(), 1);
    }

    void storedKeyIsReturnedWithoutItsTrailingNewline() {
        FakeProcessRunner runner;
        int timeoutMs = 0;
        runner.handler = [&](const ProcessSpec &spec) {
            timeoutMs = spec.timeoutMs;
            return processOk(testKey.toUtf8() + "\n");
        };
        KeyringSecretStore store(runner, emptyEnvironment(), "secret-tool");

        const SecretLookup lookup = store.lookup();
        QCOMPARE(lookup.source, SecretLookup::Source::Keyring);
        QCOMPARE(lookup.key, testKey);
        QVERIFY(!lookup.error);
        QCOMPARE(runner.calls.size(), 1);
        QCOMPARE(runner.calls[0].program, QString("secret-tool"));
        QCOMPARE(runner.calls[0].arguments, QStringList{"lookup"} + attributes);
        QVERIFY(runner.calls[0].waitedFor);
        QCOMPARE(timeoutMs, timing::keyringTimeoutMs);
    }

    void keyWithoutNewlineIsReturnedWhole() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &) { return processOk(testKey.toUtf8()); };
        KeyringSecretStore store(runner, emptyEnvironment());

        QCOMPARE(store.lookup().key, testKey);
    }

    void nothingStoredGivesNoneWithoutAnError() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &) { return processFailed(1); };
        KeyringSecretStore store(runner, emptyEnvironment());

        const SecretLookup lookup = store.lookup();
        QCOMPARE(lookup.source, SecretLookup::Source::None);
        QVERIFY(lookup.key.isEmpty());
        QVERIFY(!lookup.error);
    }

    void emptySuccessGivesNoneWithoutAnError() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &) { return processOk(); };
        KeyringSecretStore store(runner, emptyEnvironment());

        const SecretLookup lookup = store.lookup();
        QCOMPARE(lookup.source, SecretLookup::Source::None);
        QVERIFY(!lookup.error);
    }

    void stderrTextIsAKeyringError() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &) {
            return processFailed(1, {}, "secret-tool: Cannot get secret of a locked object\n");
        };
        KeyringSecretStore store(runner, emptyEnvironment());

        const SecretLookup lookup = store.lookup();
        QCOMPARE(lookup.source, SecretLookup::Source::None);
        QVERIFY(lookup.key.isEmpty());
        QVERIFY(lookup.error);
        QCOMPARE(lookup.error->code, ErrorCode::Keyring);
        QCOMPARE(lookup.error->message, QString("Fixer could not read the Gemini API key from the keyring: "
                                                "secret-tool: Cannot get secret of a locked object."));
    }

    void stderrBesideOutputIsStillAKeyringError() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &) { return processFailed(0, "something\n", "warning: odd\n"); };
        KeyringSecretStore store(runner, emptyEnvironment());

        const SecretLookup lookup = store.lookup();
        QCOMPARE(lookup.source, SecretLookup::Source::None);
        QVERIFY(lookup.key.isEmpty());
        QVERIFY(lookup.error);
        QCOMPARE(lookup.error->code, ErrorCode::Keyring);
    }

    void longStderrIsCutToOneLine() {
        FakeProcessRunner runner;
        const QByteArray noise = "line one\nline two " + QByteArray(400, 'x') + "MARKER";
        runner.handler = [&](const ProcessSpec &) { return processFailed(1, {}, noise); };
        KeyringSecretStore store(runner, emptyEnvironment());

        const SecretLookup lookup = store.lookup();
        QVERIFY(lookup.error);
        QVERIFY(!lookup.error->message.contains('\n'));
        QVERIFY(!lookup.error->message.contains("MARKER"));
        QVERIFY(lookup.error->message.contains("line one line two"));
    }

    void timeoutIsAKeyringError() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &) { return timedOut(); };
        KeyringSecretStore store(runner, emptyEnvironment());

        const SecretLookup lookup = store.lookup();
        QCOMPARE(lookup.source, SecretLookup::Source::None);
        QVERIFY(lookup.error);
        QCOMPARE(lookup.error->code, ErrorCode::Keyring);
        QCOMPARE(lookup.error->message,
                 QString("Fixer could not read the Gemini API key from the keyring: the keyring did not answer."));
    }

    void missingProgramIsAKeyringError() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &) { return processMissing(); };
        KeyringSecretStore store(runner, emptyEnvironment());

        const SecretLookup lookup = store.lookup();
        QCOMPARE(lookup.source, SecretLookup::Source::None);
        QVERIFY(lookup.error);
        QCOMPARE(lookup.error->code, ErrorCode::Keyring);
        QCOMPARE(lookup.error->message,
                 QString("Fixer could not read the Gemini API key from the keyring: secret-tool is not installed."));
    }

    void unexpectedExitCodeIsAKeyringError() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &) { return processFailed(2); };
        KeyringSecretStore store(runner, emptyEnvironment());

        const SecretLookup lookup = store.lookup();
        QCOMPARE(lookup.source, SecretLookup::Source::None);
        QVERIFY(lookup.error);
        QCOMPARE(lookup.error->code, ErrorCode::Keyring);
    }

    void storePassesTheKeyOnStdinWithExactlyFiveArguments() {
        FakeProcessRunner runner;
        int timeoutMs = 0;
        runner.handler = [&](const ProcessSpec &spec) {
            timeoutMs = spec.timeoutMs;
            return processOk();
        };
        KeyringSecretStore store(runner, emptyEnvironment());

        QVERIFY(store.store(testKey).ok());
        QCOMPARE(runner.calls.size(), 1);
        const FakeProcessRunner::Call &call = runner.calls[0];
        QCOMPARE(call.program, QString("secret-tool"));
        QCOMPARE(call.arguments, (QStringList{"store", "--label=Fixer Gemini API key"} + attributes));
        QCOMPARE(call.arguments.size(), 6);   // the subcommand and the five arguments
        QCOMPARE(call.input, testKey.toUtf8());
        QVERIFY(!runner.anyArgumentContains(testKey));
        QCOMPARE(timeoutMs, timing::keyringTimeoutMs);
    }

    void storeIgnoresTheEnvironmentKey() {
        FakeProcessRunner runner;
        QProcessEnvironment environment;
        environment.insert("GEMINI_API_KEY", "environment-key");
        KeyringSecretStore store(runner, environment);

        QVERIFY(store.store(testKey).ok());
        QCOMPARE(runner.calls.size(), 1);
        QCOMPARE(runner.calls[0].input, testKey.toUtf8());
    }

    void storeRefusesAnEmptyKey() {
        FakeProcessRunner runner;
        KeyringSecretStore store(runner, emptyEnvironment());

        const VoidResult result = store.store("");
        QVERIFY(!result.ok());
        QCOMPARE(result.error().code, ErrorCode::Usage);
        QCOMPARE(result.error().message, QString("The key is empty or contains spaces."));
        QVERIFY(runner.calls.isEmpty());
    }

    void storeRefusesAKeyWithASpace() {
        FakeProcessRunner runner;
        KeyringSecretStore store(runner, emptyEnvironment());

        const VoidResult result = store.store("AIza part two");
        QVERIFY(!result.ok());
        QCOMPARE(result.error().code, ErrorCode::Usage);
        QVERIFY(!result.error().message.contains("part"));
        QVERIFY(runner.calls.isEmpty());
    }

    void storeRefusesAKeyWithAControlCharacter() {
        FakeProcessRunner runner;
        KeyringSecretStore store(runner, emptyEnvironment());

        QVERIFY(!store.store(testKey + "\n").ok());
        QVERIFY(!store.store(testKey + QChar(0x07)).ok());
        QVERIFY(runner.calls.isEmpty());
    }

    void storeFailureIsAKeyringErrorWithoutTheKey() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &) { return processFailed(1, {}, "Cannot create an item in a locked collection"); };
        KeyringSecretStore store(runner, emptyEnvironment());

        const VoidResult result = store.store(testKey);
        QVERIFY(!result.ok());
        QCOMPARE(result.error().code, ErrorCode::Keyring);
        QVERIFY(result.error().message.contains("locked collection"));
        QVERIFY(!result.error().message.contains(testKey));
        QVERIFY(!result.error().detail.contains(testKey));
    }

    void storeFailureWithoutStderrIsStillAnError() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &) { return processFailed(1); };
        KeyringSecretStore store(runner, emptyEnvironment());

        const VoidResult result = store.store(testKey);
        QVERIFY(!result.ok());
        QCOMPARE(result.error().code, ErrorCode::Keyring);
        QVERIFY(result.error().message.endsWith('.'));
    }

    void storeFailuresAreWordedTheWayTheCatalogsKnowThem() {
        // The window shows these in the user's language through the patterns
        // in messages.cpp. They are matched by their words, so the words are
        // pinned here: change one and this fails before a Russian window
        // shows English.
        struct Case {
            ProcessResult answer;
            QString sentence;
        };
        const QString what = "Fixer could not store the Gemini API key in the keyring: ";
        const QList<Case> cases{
            {processFailed(3), what + "secret-tool exited with code 3."},
            {processFailed(1, {}, "Cannot create an item in a locked collection"),
             what + "Cannot create an item in a locked collection."},
            {processMissing(), what + "secret-tool is not installed."},
            {timedOut(), what + "the keyring did not answer."},
        };
        const Messages russian(Localizer("ru"));
        for (const Case &expected : cases) {
            FakeProcessRunner runner;
            runner.handler = [&expected](const ProcessSpec &) { return expected.answer; };
            KeyringSecretStore store(runner, emptyEnvironment());
            const VoidResult result = store.store(testKey);
            QVERIFY(!result.ok());
            QCOMPARE(result.error().message, expected.sentence);
            const QString shown = russian.describe(result.error());
            QVERIFY2(shown.startsWith(QString::fromUtf8("Fixer не смог сохранить API-ключ Gemini в связке ключей: ")),
                     qPrintable(shown));
        }
        QCOMPARE(russian.describe(Error{ErrorCode::Usage, "The key is empty or contains spaces.", {}}),
                 QString::fromUtf8("Ключ пуст или содержит пробелы."));
    }

    void storeWithMissingProgramIsAKeyringError() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &) { return processMissing(); };
        KeyringSecretStore store(runner, emptyEnvironment());

        const VoidResult result = store.store(testKey);
        QVERIFY(!result.ok());
        QCOMPARE(result.error().code, ErrorCode::Keyring);
        QVERIFY(result.error().message.contains("secret-tool is not installed"));
    }

    void clearRunsSecretToolClear() {
        FakeProcessRunner runner;
        KeyringSecretStore store(runner, emptyEnvironment(), "/opt/bin/secret-tool");

        QVERIFY(store.clear().ok());
        QCOMPARE(runner.calls.size(), 1);
        QCOMPARE(runner.calls[0].program, QString("/opt/bin/secret-tool"));
        QCOMPARE(runner.calls[0].arguments, QStringList{"clear"} + attributes);
        QVERIFY(runner.calls[0].input.isEmpty());
    }

    void clearFailureIsAKeyringError() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &) { return timedOut(); };
        KeyringSecretStore store(runner, emptyEnvironment());

        const VoidResult result = store.clear();
        QVERIFY(!result.ok());
        QCOMPARE(result.error().code, ErrorCode::Keyring);
        QVERIFY(result.error().message.contains("the keyring did not answer"));
    }
};

QTEST_GUILESS_MAIN(SecretsTests)
#include "secrets_tests.moc"
