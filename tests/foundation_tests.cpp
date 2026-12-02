#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSet>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <csignal>
#include <cstdio>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "cancel.h"
#include "clock.h"
#include "config.h"
#include "fakes.h"
#include "log.h"
#include "paths.h"
#include "process.h"
#include "result.h"
#include "textutil.h"
#include "types.h"

using namespace fixer;

namespace {

// The permission bits of a file or folder as the system reports them, so a
// test can compare against 0700 or 0600 exactly.
int modeOf(const QString &path) {
    struct stat entry {};
    if (::stat(QFile::encodeName(path).constData(), &entry) != 0)
        return -1;
    return static_cast<int>(entry.st_mode & 07777);
}

bool writePlainFile(const QString &path, const QByteArray &content) {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    return file.write(content) == content.size();
}

QByteArray readFile(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return file.readAll();
}

ProcessSpec shell(const QString &script, const QByteArray &input = {}, int timeoutMs = 5000) {
    ProcessSpec spec;
    spec.program = "/bin/sh";
    spec.arguments = {"-c", script};
    spec.input = input;
    spec.timeoutMs = timeoutMs;
    return spec;
}

// Loads `json` written as a config file in a fresh temporary home.
Result<Config> loadConfigText(const QByteArray &json, QStringList *unknownKeys = nullptr) {
    test::TempHome home;
    QDir().mkpath(home.paths.configDir);
    if (!writePlainFile(home.paths.configFile, json))
        return Error{ErrorCode::Internal, "The test could not write config.json.", {}};
    return Config::load(home.paths.configFile, unknownKeys);
}

// Runs `body` with this process's stderr sent to a file and returns what it wrote.
template <typename Body>
QByteArray captureStderr(const QString &file, Body body) {
    fflush(stderr);
    const int saved = ::dup(STDERR_FILENO);
    const int target = ::open(QFile::encodeName(file).constData(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    ::dup2(target, STDERR_FILENO);
    ::close(target);
    body();
    fflush(stderr);
    ::dup2(saved, STDERR_FILENO);
    ::close(saved);
    return readFile(file);
}

} // namespace

class FoundationTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        // debugEnabled() reads the variable only once, so it is set before
        // anything in this program can ask.
        qputenv("FIXER_DEBUG", "1");
    }

    // result.h

    void errorCodeNamesAreCamelCaseEnumerators() {
        QCOMPARE(errorCodeName(ErrorCode::NoSelection), QString("noSelection"));
        QCOMPARE(errorCodeName(ErrorCode::WindowChanged), QString("windowChanged"));
        QCOMPARE(errorCodeName(ErrorCode::Http), QString("http"));
        QCOMPARE(errorCodeName(ErrorCode::Internal), QString("internal"));
        QCOMPARE(errorCodeName(ErrorCode::ActionNotFound), QString("actionNotFound"));
        QCOMPARE(errorCodeName(ErrorCode::EmptyAnswer), QString("emptyAnswer"));
        QCOMPARE(errorCodeName(ErrorCode::Cancelled), QString("cancelled"));
        QCOMPARE(errorCodeName(ErrorCode::Unsupported), QString("unsupported"));
        QCOMPARE(errorCodeName(ErrorCode::MissingTool), QString("missingTool"));
    }

    void resultHoldsEitherValueOrError() {
        Result<int> good = 7;
        QVERIFY(good.ok());
        QCOMPARE(good.value(), 7);
        Result<int> bad = Error{ErrorCode::Usage, "Bad.", "detail"};
        QVERIFY(!bad);
        QCOMPARE(bad.error().code, ErrorCode::Usage);
        QCOMPARE(bad.error().message, QString("Bad."));
        QVERIFY(success().ok());
    }

    // types.h

    void outputModeNamesRoundTripInBothSpellings() {
        for (const OutputMode mode : {OutputMode::Replace, OutputMode::Append}) {
            QCOMPARE(outputModeFromName(outputModeMacName(mode)), std::optional<OutputMode>(mode));
            QCOMPARE(outputModeFromName(outputModeFileName(mode)), std::optional<OutputMode>(mode));
        }
        QCOMPARE(outputModeMacName(OutputMode::Replace), QString("Replace"));
        QCOMPARE(outputModeMacName(OutputMode::Append), QString("Append"));
        QCOMPARE(outputModeFileName(OutputMode::Replace), QString("replace"));
        QCOMPARE(outputModeFileName(OutputMode::Append), QString("append"));
        QCOMPARE(outputModeFromName("REPLACE"), std::optional<OutputMode>(OutputMode::Replace));
        QCOMPARE(outputModeFromName("aPPend"), std::optional<OutputMode>(OutputMode::Append));
    }

    void unknownOutputModeGivesNothing() {
        QVERIFY(!outputModeFromName("").has_value());
        QVERIFY(!outputModeFromName("insert").has_value());
        QVERIFY(!outputModeFromName(" replace").has_value());
    }

    void deliveryOutcomeNamesRoundTrip() {
        QCOMPARE(deliveryOutcomeName(DeliveryOutcome::PasteSent), QString("pasteSent"));
        QCOMPARE(deliveryOutcomeName(DeliveryOutcome::Copied), QString("copied"));
        QCOMPARE(deliveryOutcomeName(DeliveryOutcome::HistoryOnly), QString("historyOnly"));
        for (const DeliveryOutcome outcome :
             {DeliveryOutcome::PasteSent, DeliveryOutcome::Copied, DeliveryOutcome::HistoryOnly})
            QCOMPARE(deliveryOutcomeFromName(deliveryOutcomeName(outcome)), std::optional<DeliveryOutcome>(outcome));
        QVERIFY(!deliveryOutcomeFromName("pasted").has_value());
        QVERIFY(!deliveryOutcomeFromName("").has_value());
    }

    void entryStatusNamesRoundTrip() {
        const QList<QPair<EntryStatus, QString>> names{
            {EntryStatus::Running, "running"},         {EntryStatus::Succeeded, "succeeded"},
            {EntryStatus::Failed, "failed"},           {EntryStatus::Interrupted, "interrupted"},
            {EntryStatus::Cancelled, "cancelled"},
        };
        for (const auto &[status, name] : names) {
            QCOMPARE(entryStatusName(status), name);
            QCOMPARE(entryStatusFromName(name), std::optional<EntryStatus>(status));
        }
        QVERIFY(!entryStatusFromName("done").has_value());
        QVERIFY(!entryStatusFromName("").has_value());
    }

    void entryStageNamesRoundTrip() {
        const QList<QPair<EntryStage, QString>> names{
            {EntryStage::Capture, "capture"},
            {EntryStage::Generation, "generation"},
            {EntryStage::Delivery, "delivery"},
        };
        for (const auto &[stage, name] : names) {
            QCOMPARE(entryStageName(stage), name);
            QCOMPARE(entryStageFromName(name), std::optional<EntryStage>(stage));
        }
        QVERIFY(!entryStageFromName("request").has_value());
        QVERIFY(!entryStageFromName("").has_value());
    }

    // paths.h

    void pathsDefaultToHomeAndTmpWithoutXdgVariables() {
        QProcessEnvironment environment;
        environment.insert("HOME", "/home/tester");
        const Paths paths = Paths::fromEnvironment(environment);
        QCOMPARE(paths.configDir, QString("/home/tester/.config/fixer"));
        QCOMPARE(paths.actionsDir, QString("/home/tester/.config/fixer/actions"));
        QCOMPARE(paths.configFile, QString("/home/tester/.config/fixer/config.json"));
        QCOMPARE(paths.stateDir, QString("/home/tester/.local/state/fixer"));
        QCOMPARE(paths.historyDir, QString("/home/tester/.local/state/fixer/history"));
        QCOMPARE(paths.disclosedFile, QString("/home/tester/.local/state/fixer/disclosed"));
        // Without XDG_RUNTIME_DIR the lock lives beside the history, never in the shared tmp.
        const QString runtime = "/home/tester/.local/state/fixer/run";
        QCOMPARE(paths.runtimeDir, runtime);
        QCOMPARE(paths.lockFile, runtime + "/run.lock");
        QCOMPARE(paths.runFile, runtime + "/run.json");
    }

    void pathsFollowAbsoluteXdgVariables() {
        QProcessEnvironment environment;
        environment.insert("HOME", "/home/tester");
        environment.insert("XDG_CONFIG_HOME", "/data/cfg");
        environment.insert("XDG_STATE_HOME", "/data/state");
        environment.insert("XDG_RUNTIME_DIR", "/run/user/1000");
        const Paths paths = Paths::fromEnvironment(environment);
        QCOMPARE(paths.configDir, QString("/data/cfg/fixer"));
        QCOMPARE(paths.configFile, QString("/data/cfg/fixer/config.json"));
        QCOMPARE(paths.stateDir, QString("/data/state/fixer"));
        QCOMPARE(paths.historyDir, QString("/data/state/fixer/history"));
        QCOMPARE(paths.runtimeDir, QString("/run/user/1000/fixer"));
        QCOMPARE(paths.lockFile, QString("/run/user/1000/fixer/run.lock"));
        QCOMPARE(paths.runFile, QString("/run/user/1000/fixer/run.json"));
    }

    void pathsIgnoreRelativeXdgVariables() {
        QProcessEnvironment environment;
        environment.insert("HOME", "/home/tester");
        environment.insert("XDG_CONFIG_HOME", "relative/cfg");
        environment.insert("XDG_STATE_HOME", "./state");
        environment.insert("XDG_RUNTIME_DIR", "run");
        const Paths paths = Paths::fromEnvironment(environment);
        QCOMPARE(paths.configDir, QString("/home/tester/.config/fixer"));
        QCOMPARE(paths.stateDir, QString("/home/tester/.local/state/fixer"));
        QCOMPARE(paths.runtimeDir, QString("/home/tester/.local/state/fixer/run"));
    }

    void pathsUseQtHomeWithoutHomeVariable() {
        const Paths paths = Paths::fromEnvironment(QProcessEnvironment());
        QCOMPARE(paths.configDir, QDir::homePath() + "/.config/fixer");
        QCOMPARE(paths.stateDir, QDir::homePath() + "/.local/state/fixer");
    }

    void ensurePrivateDirectoryCreatesParentsWithMode0700() {
        QTemporaryDir root;
        const QString folder = root.path() + "/a/b/private";
        const VoidResult made = ensurePrivateDirectory(folder);
        QVERIFY2(made.ok(), qPrintable(made.ok() ? QString() : made.error().message));
        QVERIFY(QFileInfo(folder).isDir());
        QCOMPARE(modeOf(folder), 0700);
    }

    void ensurePrivateDirectoryRepairsWiderPermissions() {
        QTemporaryDir root;
        const QString folder = root.path() + "/open";
        QVERIFY(QDir().mkpath(folder));
        QCOMPARE(::chmod(QFile::encodeName(folder).constData(), 0755), 0);
        QVERIFY(ensurePrivateDirectory(folder).ok());
        QCOMPARE(modeOf(folder), 0700);
        // A second call on a folder that is already right changes nothing.
        QVERIFY(ensurePrivateDirectory(folder).ok());
        QCOMPARE(modeOf(folder), 0700);
    }

    void ensurePrivateDirectoryRejectsAFile() {
        QTemporaryDir root;
        const QString file = root.path() + "/plain";
        QVERIFY(writePlainFile(file, "x"));
        const VoidResult made = ensurePrivateDirectory(file);
        QVERIFY(!made.ok());
        QCOMPARE(made.error().code, ErrorCode::Internal);
        QVERIFY(made.error().message.endsWith('.'));
    }

    void writeFileAtomicallyWritesAndReplaces() {
        QTemporaryDir root;
        const QString path = root.path() + "/file.json";
        QVERIFY(writeFileAtomically(path, "first", false).ok());
        QCOMPARE(readFile(path), QByteArray("first"));
        QVERIFY(writeFileAtomically(path, "second, longer", false).ok());
        QCOMPARE(readFile(path), QByteArray("second, longer"));
        QVERIFY(writeFileAtomically(path, "3", false).ok());
        QCOMPARE(readFile(path), QByteArray("3"));
        // No temporary file is left beside it.
        QCOMPARE(QDir(root.path()).entryList(QDir::Files | QDir::Hidden), QStringList{"file.json"});
    }

    void writeFileAtomicallyCreatesTheParentFolder() {
        QTemporaryDir root;
        const QString path = root.path() + "/new/deeper/file.txt";
        QVERIFY(writeFileAtomically(path, "content", false).ok());
        QCOMPARE(readFile(path), QByteArray("content"));
    }

    void writeFileAtomicallyMakesPrivateFiles0600() {
        QTemporaryDir root;
        const QString fresh = root.path() + "/history/entry.json";
        QVERIFY(writeFileAtomically(fresh, "{}", true).ok());
        QCOMPARE(modeOf(fresh), 0600);
        QCOMPARE(modeOf(root.path() + "/history"), 0700);
    }

    void writeFileAtomicallyNarrowsAReplacedFileTo0600() {
        QTemporaryDir root;
        const QString path = root.path() + "/wide.json";
        QVERIFY(writePlainFile(path, "old"));
        QCOMPARE(::chmod(QFile::encodeName(path).constData(), 0644), 0);
        QVERIFY(writeFileAtomically(path, "new", true).ok());
        QCOMPARE(readFile(path), QByteArray("new"));
        QCOMPARE(modeOf(path), 0600);
    }

    void writeFileAtomicallyFailsWhereNothingCanBeWritten() {
        QTemporaryDir root;
        const QString blocker = root.path() + "/blocker";
        QVERIFY(writePlainFile(blocker, "a file, not a folder"));
        const VoidResult written = writeFileAtomically(blocker + "/file.txt", "x", false);
        QVERIFY(!written.ok());
        QCOMPARE(written.error().code, ErrorCode::Internal);
    }

    // config.h

    void missingConfigFileGivesTheDefaults() {
        test::TempHome home;
        QStringList unknown;
        const Result<Config> loaded = Config::load(home.paths.configFile, &unknown);
        QVERIFY(loaded.ok());
        const Config &config = loaded.value();
        QCOMPARE(config.defaultModel, QString("models/gemini-3.6-flash"));
        QCOMPARE(config.retentionDays, 30);
        QCOMPARE(config.verifySelection, true);
        QCOMPARE(config.pasteInTerminals, false);
        QCOMPARE(config.terminalClasses, Config::defaultTerminalClasses());
        QCOMPARE(config.strictSelection, false);
        QCOMPARE(config.keepResultInClipboard, false);
        QCOMPARE(config.pasteSettleMs, 500);
        QCOMPARE(config.maxInputChars, 20000);
        QCOMPARE(config.captureTimeoutMs, 400);
        QCOMPARE(config.copyKey, QString("auto"));
        QCOMPARE(config.pasteKey, QString("auto"));
        QVERIFY(unknown.isEmpty());
    }

    void defaultTerminalClassesCoverTheCommonTerminals() {
        const QStringList classes = Config::defaultTerminalClasses();
        for (const char *name : {"Alacritty", "kitty", "foot", "footclient", "org.codeberg.dnkl.foot",
                                 "com.mitchellh.ghostty", "ghostty", "org.wezfurlong.wezterm", "wezterm",
                                 "org.kde.konsole", "konsole", "org.gnome.Terminal", "gnome-terminal-server",
                                 "org.gnome.Console", "kgx", "org.gnome.Ptyxis", "xterm", "XTerm", "URxvt", "st",
                                 "st-256color", "tilix", "terminator", "xfce4-terminal",
                                 "com.raggesilver.BlackBox", "rio", "contour", "cool-retro-term"})
            QVERIFY2(classes.contains(QString(name)), name);
    }

    void configReadsEveryKey() {
        const QByteArray json = R"({
            "default_model": "models/gemini-9-pro",
            "retention_days": 7,
            "verify_selection": false,
            "paste_in_terminals": true,
            "terminal_classes": ["myterm", "other"],
            "strict_selection": true,
            "keep_result_in_clipboard": true,
            "paste_settle_ms": 1200,
            "max_input_chars": 500,
            "capture_timeout_ms": 900,
            "copy_key": "code:54",
            "paste_key": "code:9999"
        })";
        QStringList unknown;
        const Result<Config> loaded = loadConfigText(json, &unknown);
        QVERIFY2(loaded.ok(), qPrintable(loaded.ok() ? QString() : loaded.error().message));
        const Config &config = loaded.value();
        QCOMPARE(config.defaultModel, QString("models/gemini-9-pro"));
        QCOMPARE(config.retentionDays, 7);
        QCOMPARE(config.verifySelection, false);
        QCOMPARE(config.pasteInTerminals, true);
        QCOMPARE(config.terminalClasses, (QStringList{"myterm", "other"}));
        QCOMPARE(config.strictSelection, true);
        QCOMPARE(config.keepResultInClipboard, true);
        QCOMPARE(config.pasteSettleMs, 1200);
        QCOMPARE(config.maxInputChars, 500);
        QCOMPARE(config.captureTimeoutMs, 900);
        QCOMPARE(config.copyKey, QString("code:54"));
        QCOMPARE(config.pasteKey, QString("code:9999"));
        QVERIFY(unknown.isEmpty());
    }

    void configAcceptsTheEdgesOfEachRange() {
        const Result<Config> low = loadConfigText(
            R"({"retention_days": 0, "paste_settle_ms": 0, "max_input_chars": 1, "capture_timeout_ms": 50,
                "copy_key": "code:1", "terminal_classes": []})");
        QVERIFY(low.ok());
        QCOMPARE(low.value().retentionDays, 0);
        QCOMPARE(low.value().pasteSettleMs, 0);
        QCOMPARE(low.value().maxInputChars, 1);
        QCOMPARE(low.value().captureTimeoutMs, 50);
        QCOMPARE(low.value().copyKey, QString("code:1"));
        QVERIFY(low.value().terminalClasses.isEmpty());

        const Result<Config> high = loadConfigText(
            R"({"retention_days": 90, "paste_settle_ms": 5000, "max_input_chars": 1000000,
                "capture_timeout_ms": 5000.0, "paste_key": "auto"})");
        QVERIFY(high.ok());
        QCOMPARE(high.value().retentionDays, 90);
        QCOMPARE(high.value().pasteSettleMs, 5000);
        QCOMPARE(high.value().maxInputChars, 1000000);
        QCOMPARE(high.value().captureTimeoutMs, 5000);
    }

    void configRejectsBadValuesNamingTheKey_data() {
        QTest::addColumn<QByteArray>("json");
        QTest::addColumn<QString>("key");
        QTest::newRow("model with a space") << QByteArray(R"({"default_model": "models/x y"})") << "default_model";
        QTest::newRow("model not a string") << QByteArray(R"({"default_model": 5})") << "default_model";
        QTest::newRow("retention 14") << QByteArray(R"({"retention_days": 14})") << "retention_days";
        QTest::newRow("retention string") << QByteArray(R"({"retention_days": "30"})") << "retention_days";
        QTest::newRow("verify string") << QByteArray(R"({"verify_selection": "yes"})") << "verify_selection";
        QTest::newRow("paste_in_terminals number") << QByteArray(R"({"paste_in_terminals": 1})") << "paste_in_terminals";
        QTest::newRow("strict null") << QByteArray(R"({"strict_selection": null})") << "strict_selection";
        QTest::newRow("keep string") << QByteArray(R"({"keep_result_in_clipboard": "true"})") << "keep_result_in_clipboard";
        QTest::newRow("classes string") << QByteArray(R"({"terminal_classes": "kitty"})") << "terminal_classes";
        QTest::newRow("classes mixed") << QByteArray(R"({"terminal_classes": ["kitty", 3]})") << "terminal_classes";
        QTest::newRow("settle above") << QByteArray(R"({"paste_settle_ms": 5001})") << "paste_settle_ms";
        QTest::newRow("settle below") << QByteArray(R"({"paste_settle_ms": -1})") << "paste_settle_ms";
        QTest::newRow("settle fraction") << QByteArray(R"({"paste_settle_ms": 1.5})") << "paste_settle_ms";
        QTest::newRow("settle string") << QByteArray(R"({"paste_settle_ms": "500"})") << "paste_settle_ms";
        QTest::newRow("max input zero") << QByteArray(R"({"max_input_chars": 0})") << "max_input_chars";
        QTest::newRow("max input above") << QByteArray(R"({"max_input_chars": 1000001})") << "max_input_chars";
        QTest::newRow("capture below") << QByteArray(R"({"capture_timeout_ms": 49})") << "capture_timeout_ms";
        QTest::newRow("capture above") << QByteArray(R"({"capture_timeout_ms": 5001})") << "capture_timeout_ms";
        QTest::newRow("copy five digits") << QByteArray(R"({"copy_key": "code:12345"})") << "copy_key";
        QTest::newRow("copy no digits") << QByteArray(R"({"copy_key": "code:"})") << "copy_key";
        QTest::newRow("copy trailing newline") << QByteArray(R"({"copy_key": "code:54\n"})") << "copy_key";
        QTest::newRow("paste a name") << QByteArray(R"({"paste_key": "ctrl+v"})") << "paste_key";
        QTest::newRow("paste upper auto") << QByteArray(R"({"paste_key": "AUTO"})") << "paste_key";
        QTest::newRow("paste number") << QByteArray(R"({"paste_key": 55})") << "paste_key";
    }

    void configRejectsBadValuesNamingTheKey() {
        QFETCH(QByteArray, json);
        QFETCH(QString, key);
        const Result<Config> loaded = loadConfigText(json);
        QVERIFY(!loaded.ok());
        QCOMPARE(loaded.error().code, ErrorCode::Usage);
        QVERIFY2(loaded.error().message.startsWith("config.json: " + key + " must be "),
                 qPrintable(loaded.error().message));
        QVERIFY(loaded.error().message.endsWith('.'));
    }

    void retentionErrorListsTheAllowedValues() {
        const Result<Config> loaded = loadConfigText(R"({"retention_days": 14})");
        QVERIFY(!loaded.ok());
        QCOMPARE(loaded.error().message, QString("config.json: retention_days must be 0, 7, 30 or 90."));
    }

    void configThatIsNotAJsonObjectIsAnError_data() {
        QTest::addColumn<QByteArray>("json");
        QTest::addColumn<bool>("isJson");
        QTest::newRow("array") << QByteArray("[1, 2]") << true;
        QTest::newRow("string") << QByteArray("\"text\"") << false;
        QTest::newRow("broken") << QByteArray("{\"retention_days\": ") << false;
        QTest::newRow("not json") << QByteArray("retention_days = 7") << false;
        QTest::newRow("empty") << QByteArray() << false;
    }

    void configThatIsNotAJsonObjectIsAnError() {
        QFETCH(QByteArray, json);
        QFETCH(bool, isJson);
        const Result<Config> loaded = loadConfigText(json);
        QVERIFY(!loaded.ok());
        QCOMPARE(loaded.error().code, ErrorCode::Usage);
        if (isJson) {
            QCOMPARE(loaded.error().message, QString("config.json must be a JSON object."));
        } else {
            // The sentence everybody prints says what is wrong and where.
            QVERIFY2(loaded.error().message.startsWith("config.json is not valid JSON: "),
                     qPrintable(loaded.error().message));
            QVERIFY2(loaded.error().message.endsWith(" at line 1."), qPrintable(loaded.error().message));
        }
        // The parser's words, never a piece of the file.
        QVERIFY(!loaded.error().message.contains("retention_days"));
        QVERIFY(!loaded.error().detail.contains("retention_days"));
    }

    void unknownConfigKeysAreCollectedAndNotErrors() {
        QStringList unknown;
        const Result<Config> loaded =
            loadConfigText(R"({"theme": "dark", "retention_days": 7, "retentionDays": 30})", &unknown);
        QVERIFY(loaded.ok());
        QCOMPARE(loaded.value().retentionDays, 7);
        unknown.sort();
        QCOMPARE(unknown, (QStringList{"retentionDays", "theme"}));
        // Without a list to fill, unknown keys are simply ignored.
        QVERIFY(loadConfigText(R"({"theme": "dark"})").ok());
    }

    // clock.h

    void systemClockMeasuresSleepsAndGivesUtc() {
        SystemClock clock;
        const qint64 before = clock.elapsedMs();
        clock.sleepMs(30);
        QVERIFY(clock.elapsedMs() - before >= 30);
        clock.sleepMs(0);
        clock.sleepMs(-5);
        const QDateTime now = clock.now();
        QCOMPARE(now.offsetFromUtc(), 0);
        QVERIFY(qAbs(now.msecsTo(QDateTime::currentDateTimeUtc())) < 5000);
    }

    // process.h

    void runPassesInputAndCollectsOutputErrorsAndExitCode() {
        SystemProcessRunner runner;
        const ProcessResult result =
            runner.run(shell("cat; printf 'to stderr' >&2; exit 3", QByteArray("from stdin\nsecond line")));
        QVERIFY(result.started);
        QVERIFY(!result.timedOut);
        QCOMPARE(result.exitCode, 3);
        QCOMPARE(result.output, QByteArray("from stdin\nsecond line"));
        QCOMPARE(result.errorOutput, QByteArray("to stderr"));
        QVERIFY(!result.succeeded());
    }

    void runSucceedsOnExitCodeZero() {
        SystemProcessRunner runner;
        const ProcessResult result = runner.run(shell("printf ok"));
        QVERIFY(result.succeeded());
        QCOMPARE(result.output, QByteArray("ok"));
    }

    void runClosesStdinEvenWithoutInput() {
        SystemProcessRunner runner;
        // cat ends only when its stdin is closed; a pipe left open would time out.
        const ProcessResult result = runner.run(shell("cat", {}, 3000));
        QVERIFY(result.succeeded());
        QVERIFY(result.output.isEmpty());
    }

    void runDeliversInputLargerThanAPipe() {
        SystemProcessRunner runner;
        const QByteArray input(1024 * 1024, 'x');
        const ProcessResult result = runner.run(shell("cat", input, 10000));
        QVERIFY(result.succeeded());
        QCOMPARE(result.output.size(), input.size());
        QCOMPARE(result.output, input);
    }

    void runKillsAProgramThatTakesTooLong() {
        SystemProcessRunner runner;
        ProcessSpec spec;
        spec.program = "sleep";
        spec.arguments = {"5"};
        spec.timeoutMs = 200;
        QElapsedTimer timer;
        timer.start();
        const ProcessResult result = runner.run(spec);
        QVERIFY(timer.elapsed() < 2500);
        QVERIFY(result.started);
        QVERIFY(result.timedOut);
        QCOMPARE(result.exitCode, -1);
        QVERIFY(!result.succeeded());
    }

    void runReportsAMissingProgramAsNotStarted() {
        SystemProcessRunner runner;
        ProcessSpec spec;
        spec.program = "/nonexistent/fixer-no-such-program";
        const ProcessResult result = runner.run(spec);
        QVERIFY(!result.started);
        QVERIFY(!result.timedOut);
        QCOMPARE(result.exitCode, -1);
        QVERIFY(!result.succeeded());
    }

    void runReportsACrashAsExitCodeMinusOne() {
        SystemProcessRunner runner;
        const ProcessResult result = runner.run(shell("kill -9 $$"));
        QVERIFY(result.started);
        QVERIFY(!result.timedOut);
        QCOMPARE(result.exitCode, -1);
    }

    void childNeverSeesTheApiKey() {
        qputenv("GEMINI_API_KEY", "test-key-that-must-not-leak");
        qputenv("FIXER_TEST_MARKER", "visible");
        SystemProcessRunner runner;
        const ProcessResult result = runner.run(shell("printf %s \"$GEMINI_API_KEY\"; printf %s \"$FIXER_TEST_MARKER\""));
        qunsetenv("GEMINI_API_KEY");
        qunsetenv("FIXER_TEST_MARKER");
        QVERIFY(result.succeeded());
        // The rest of the environment is passed on; only the key is missing.
        QCOMPARE(result.output, QByteArray("visible"));
    }

    void discardOutputSendsBothStreamsAway() {
        SystemProcessRunner runner;
        ProcessSpec spec = shell("cat; printf out; printf err >&2; exit 4", QByteArray("input"));
        spec.discardOutput = true;
        const ProcessResult result = runner.run(spec);
        QVERIFY(result.started);
        QVERIFY(!result.timedOut);
        QCOMPARE(result.exitCode, 4);
        QVERIFY(result.output.isEmpty());
        QVERIFY(result.errorOutput.isEmpty());
    }

    void discardOutputDoesNotWaitForAChildThatKeepsRunning() {
        SystemProcessRunner runner;
        // Like wl-copy: the program ends but leaves a child behind that holds
        // its stdout. With pipes this would wait for the child.
        ProcessSpec spec = shell("sleep 3 & exit 0", {}, 2000);
        spec.discardOutput = true;
        QElapsedTimer timer;
        timer.start();
        const ProcessResult result = runner.run(spec);
        QVERIFY(timer.elapsed() < 1500);
        QVERIFY(result.succeeded());
    }

    void startThenWaitGivesTheResultAndRemembersIt() {
        SystemProcessRunner runner;
        std::unique_ptr<RunningProcess> running = runner.start(shell("cat; exit 6", QByteArray("abc")));
        QVERIFY(running);
        const ProcessResult first = running->wait(3000);
        QVERIFY(first.started);
        QVERIFY(!first.timedOut);
        QCOMPARE(first.exitCode, 6);
        QCOMPARE(first.output, QByteArray("abc"));
        const ProcessResult second = running->wait(3000);
        QCOMPARE(second.exitCode, 6);
        QCOMPARE(second.output, QByteArray("abc"));
    }

    void startReturnsAtOnceAndWaitTimesOut() {
        SystemProcessRunner runner;
        QElapsedTimer timer;
        timer.start();
        ProcessSpec spec;
        spec.program = "sleep";
        spec.arguments = {"5"};
        std::unique_ptr<RunningProcess> running = runner.start(spec);
        QVERIFY(timer.elapsed() < 1500);
        const ProcessResult result = running->wait(200);
        QVERIFY(timer.elapsed() < 3000);
        QVERIFY(result.started);
        QVERIFY(result.timedOut);
        QCOMPARE(result.exitCode, -1);
        QVERIFY(running->wait(200).timedOut);
    }

    void startOfAMissingProgramWaitsAsNotStarted() {
        SystemProcessRunner runner;
        ProcessSpec spec;
        spec.program = "/nonexistent/fixer-no-such-program";
        std::unique_ptr<RunningProcess> running = runner.start(spec);
        QVERIFY(running);
        const ProcessResult result = running->wait(1000);
        QVERIFY(!result.started);
        QCOMPARE(result.exitCode, -1);
    }

    void aProcessNeverWaitedForIsEndedWithinItsGrace() {
        SystemProcessRunner runner;
        ProcessSpec spec;
        spec.program = "sleep";
        spec.arguments = {"5"};
        QElapsedTimer timer;
        timer.start();
        {
            std::unique_ptr<RunningProcess> running = runner.start(spec);
        }
        QVERIFY(timer.elapsed() < 3500);
    }

    void startDetachedRunsWithTheScrubbedEnvironment() {
        QTemporaryDir root;
        const QString file = root.path() + "/detached.txt";
        qputenv("GEMINI_API_KEY", "test-key-that-must-not-leak");
        SystemProcessRunner runner;
        const bool started = runner.startDetached(
            "/bin/sh", {"-c", "printf '%s' \"$GEMINI_API_KEY\" > \"$1.part\"; printf done >> \"$1.part\"; mv \"$1.part\" \"$1\"",
                        "sh", file});
        qunsetenv("GEMINI_API_KEY");
        QVERIFY(started);
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(file), 5000);
        QCOMPARE(readFile(file), QByteArray("done"));
    }

    void startDetachedReportsAMissingProgram() {
        SystemProcessRunner runner;
        QVERIFY(!runner.startDetached("/nonexistent/fixer-no-such-program", {}));
    }

    void runAttachedReturnsTheExitCode() {
        SystemProcessRunner runner;
        QCOMPARE(runner.runAttached("/bin/sh", {"-c", "exit 5"}), 5);
        QCOMPARE(runner.runAttached("/bin/sh", {"-c", "exit 0"}), 0);
        QCOMPARE(runner.runAttached("/nonexistent/fixer-no-such-program", {}), -1);
    }

    // cancel.h

    void cancelTokenEmitsOnlyOnce() {
        CancelToken token;
        QSignalSpy spy(&token, &CancelToken::cancelled);
        QVERIFY(!token.isCancelled());
        token.cancel();
        QVERIFY(token.isCancelled());
        token.cancel();
        QCOMPARE(spy.count(), 1);
    }

    void signalCancellerTurnsSigtermIntoCancel() {
        CancelToken token;
        QSignalSpy spy(&token, &CancelToken::cancelled);
        {
            SignalCanceller canceller(&token);
            QVERIFY(!token.isCancelled());
            QCOMPARE(::raise(SIGTERM), 0);
            // The flag is seen at once, before any event loop has run.
            QVERIFY(token.isCancelled());
            QCOMPARE(spy.count(), 0);
            QCoreApplication::processEvents();
            QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, 2000);
            // A second signal does not announce it again.
            QCOMPARE(::raise(SIGINT), 0);
            QCoreApplication::processEvents();
            QCOMPARE(spy.count(), 1);
        }
        // Without the canceller the token stays cancelled.
        QVERIFY(token.isCancelled());
    }

    void signalCancellerKeepsTheTokenCancelledAfterItIsGone() {
        CancelToken token;
        QSignalSpy spy(&token, &CancelToken::cancelled);
        {
            SignalCanceller canceller(&token);
            QCOMPARE(::raise(SIGHUP), 0);
            QVERIFY(token.isCancelled());
            // Destroyed before the event loop delivered the wake-up.
        }
        QVERIFY(token.isCancelled());
        QCOMPARE(spy.count(), 1);
    }

    void aNewSignalCancellerStartsUncancelled() {
        CancelToken token;
        SignalCanceller canceller(&token);
        QVERIFY(!token.isCancelled());
    }

    // textutil.h

    void codePointCountCountsAnEmojiAsOne() {
        QCOMPARE(codePointCount(QString()), 0);
        QCOMPARE(codePointCount("abc"), 3);
        const QString withEmoji = QString::fromUtf8("a\xF0\x9F\x98\x80" "b");
        QCOMPARE(withEmoji.size(), 4);
        QCOMPARE(codePointCount(withEmoji), 3);
        QCOMPARE(codePointCount(QString::fromUtf8("Привет")), 6);
    }

    void slugifyMakesFileNames_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QString>("slug");
        QTest::newRow("arrow") << QString::fromUtf8("Translate \xE2\x86\x92 English") << "translate-english";
        QTest::newRow("russian") << QString::fromUtf8("Исправить текст") << "ispravit-tekst";
        QTest::newRow("russian digraphs") << QString::fromUtf8("Щука, ёж и ящерица") << "shchuka-yozh-i-yashcheritsa";
        QTest::newRow("hard and soft signs") << QString::fromUtf8("Объявление: Мальчик") << "obyavlenie-malchik";
        QTest::newRow("russian kh ts ch sh yu y")
            << QString::fromUtf8("Хоккей цирк чай шум юла йод") << "khokkey-tsirk-chay-shum-yula-yod";
        QTest::newRow("ukrainian") << QString::fromUtf8("Їжак Ґава Єнот і") << "yizhak-gava-yenot-i";
        QTest::newRow("latin and digits") << "  --Fix   Grammar 2!!  " << "fix-grammar-2";
        QTest::newRow("underscores") << "fix_grammar__now" << "fix-grammar-now";
        QTest::newRow("other script dropped") << QString::fromUtf8("日本語") << "";
        QTest::newRow("only punctuation") << "!!! ---" << "";
        QTest::newRow("empty") << "" << "";
    }

    void slugifyMakesFileNames() {
        QFETCH(QString, name);
        QFETCH(QString, slug);
        QCOMPARE(slugify(name), slug);
    }

    void slugifyCutsAtSixtyWithoutATrailingDash() {
        QCOMPARE(slugify(QString(100, 'a')), QString(60, 'a'));
        // The cut falls right after a dash, which then goes too.
        QCOMPARE(slugify(QString(59, 'a') + " bcd"), QString(59, 'a'));
        QVERIFY(isValidActionName(slugify(QString::fromUtf8("Очень длинное название действия, которое никто не прочтёт до конца"))));
    }

    void actionNamesAreLatinDigitsAndDashes() {
        QVERIFY(isValidActionName("fix-grammar"));
        QVERIFY(isValidActionName("a"));
        QVERIFY(isValidActionName("Fix-2"));
        QVERIFY(isValidActionName("9-lives-"));
        QVERIFY(isValidActionName(QString(80, 'a')));
        QVERIFY(!isValidActionName(QString(81, 'a')));
        QVERIFY(!isValidActionName(""));
        QVERIFY(!isValidActionName("-fix"));
        QVERIFY(!isValidActionName("fix grammar"));
        QVERIFY(!isValidActionName("fix_grammar"));
        QVERIFY(!isValidActionName("fix\n"));
        QVERIFY(!isValidActionName("../etc"));
        QVERIFY(!isValidActionName(QString::fromUtf8("ёж")));
    }

    void modelIdsAreLatinDigitsAndFourPunctuationMarks() {
        QVERIFY(isValidModelId("models/gemini-3.6-flash"));
        QVERIFY(isValidModelId("a_b.c-d/E9"));
        QVERIFY(isValidModelId(QString(200, 'm')));
        QVERIFY(!isValidModelId(QString(201, 'm')));
        QVERIFY(!isValidModelId(""));
        QVERIFY(!isValidModelId("models/x?key=1"));
        QVERIFY(!isValidModelId("models/x y"));
        QVERIFY(!isValidModelId("models/x\n"));
        QVERIFY(!isValidModelId("models/x#y"));
        // An id is a path inside the service, never a way out of it.
        QVERIFY(!isValidModelId("models/../../x"));
        QVERIFY(!isValidModelId("models//x"));
        QVERIFY(!isValidModelId("/models/x"));
        QVERIFY(!isValidModelId("models/x/"));
        QVERIFY(!isValidModelId(QString::fromUtf8("models/модель")));
    }

    void withoutTerminalControlsReplacesEscapesAndKeepsTheText() {
        const QString replacement = QString(QChar(0xFFFD));
        // An escape sequence that would set the terminal's title.
        QCOMPARE(withoutTerminalControls(QString("safe ") + QChar(0x1B) + "]0;title" + QChar(0x07) + " text"),
                 "safe " + replacement + "]0;title" + replacement + " text");
        // Line breaks and tabs are text; a carriage return could overwrite the line.
        QCOMPARE(withoutTerminalControls("one\n\ttwo\rthree"), "one\n\ttwo" + replacement + "three");
        // DEL and the C1 controls, which some terminals read like ESC.
        QCOMPARE(withoutTerminalControls(QString("a") + QChar(0x7F) + QChar(0x9B) + "31m"),
                 "a" + replacement + replacement + "31m");
        // Everything else stays, other alphabets and emoji included.
        const QString plain = QString::fromUtf8("Привет, мир — \xF0\x9F\x99\x82 100%");
        QCOMPARE(withoutTerminalControls(plain), plain);
        QCOMPARE(withoutTerminalControls({}), QString());
    }

    void singleLineDropsControlAndFormatCharacters() {
        QCOMPARE(singleLine(QString::fromUtf8("a\x01" "b\x7F" "c\xE2\x80\x8B" "d"), 100), QString("abcd"));
        QCOMPARE(singleLine(QString("a") + QChar(0x1B) + "[31mred", 100), QString("a[31mred"));
    }

    void singleLineCollapsesWhitespaceAndLineBreaks() {
        QCOMPARE(singleLine("  one\n\ttwo\r\n\n three  ", 100), QString("one two three"));
        QCOMPARE(singleLine("\n\n", 100), QString());
        QCOMPARE(singleLine("a \x01 b", 100), QString("a b"));
    }

    void singleLineTruncatesByCodePointsWithAnEllipsis() {
        const QString emoji = QString::fromUtf8("\xF0\x9F\x98\x80");
        const QString ellipsis = QString(QChar(0x2026));
        // Seven code points cut to four: three of them and the ellipsis.
        QCOMPARE(singleLine("ab" + emoji + "cdef", 4), "ab" + emoji + ellipsis);
        // Four code points in five UTF-16 units fit into four.
        QCOMPARE(singleLine("ab" + emoji + "c", 4), "ab" + emoji + "c");
        QCOMPARE(singleLine("abcdef", 6), QString("abcdef"));
        QCOMPARE(singleLine("abcdefg", 6), "abcde" + ellipsis);
        QCOMPARE(singleLine("abc", 1), ellipsis);
        QCOMPARE(singleLine("abc", 0), QString());
        QCOMPARE(codePointCount(singleLine(QString(500, 'x'), 300)), 300);
    }

    void newUuidIsLowerCaseWithoutBraces() {
        const QString uuid = newUuid();
        QCOMPARE(uuid.size(), 36);
        QCOMPARE(uuid, uuid.toLower());
        QVERIFY(!uuid.contains('{'));
        QVERIFY(QRegularExpression("^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$")
                    .match(uuid)
                    .hasMatch());
        QVERIFY(newUuid() != uuid);
    }

    void sentinelsHaveTheShapeAndAreUnique() {
        QSet<QByteArray> seen;
        const QRegularExpression shape("^fixer-sentinel-[0-9a-f]{32}$");
        for (int index = 0; index < 200; ++index) {
            const QByteArray sentinel = makeSentinel();
            QVERIFY(shape.match(QString::fromLatin1(sentinel)).hasMatch());
            QVERIFY(isSentinel(sentinel));
            seen.insert(sentinel);
        }
        QCOMPARE(seen.size(), 200);
    }

    void isSentinelRejectsAnythingElse() {
        const QByteArray hex(32, 'a');
        QVERIFY(isSentinel("fixer-sentinel-" + hex));
        QVERIFY(!isSentinel("fixer-sentinel-" + QByteArray(32, 'A')));
        QVERIFY(!isSentinel("fixer-sentinel-" + QByteArray(31, 'a')));
        QVERIFY(!isSentinel("fixer-sentinel-" + hex + "a"));
        QVERIFY(!isSentinel("fixer-sentinel-" + hex + "\n"));
        QVERIFY(!isSentinel("fixer-sentinel-" + QByteArray(31, 'a') + "g"));
        QVERIFY(!isSentinel("fixer-sentinal-" + hex));
        QVERIFY(!isSentinel(" fixer-sentinel-" + QByteArray(31, 'a')));
        QVERIFY(!isSentinel("ordinary clipboard text"));
        QVERIFY(!isSentinel(QByteArray()));
    }

    // log.h

    void debugStepPrintsTheElapsedTimeAndTheStep() {
        QVERIFY(debugEnabled());
        QTemporaryDir root;
        const QByteArray written = captureStderr(root.path() + "/stderr.txt", [] {
            debugStep("capture: copied 23 chars");
            debugStep("request: sent");
        });
        const QList<QByteArray> lines = written.split('\n');
        QCOMPARE(lines.size(), 3);
        QVERIFY(lines.at(2).isEmpty());
        const QRegularExpression first("^\\[fixer \\+ {0,4}\\d{1,5}ms\\] capture: copied 23 chars$");
        QVERIFY2(first.match(QString::fromUtf8(lines.at(0))).hasMatch(), lines.at(0).constData());
        QVERIFY2(QString::fromUtf8(lines.at(1)).endsWith("ms] request: sent"), lines.at(1).constData());
        // The number is right-aligned to five places.
        QCOMPARE(lines.at(0).indexOf("ms]"), QByteArray("[fixer +").size() + 5);
    }
};

QTEST_GUILESS_MAIN(FoundationTests)
#include "foundation_tests.moc"
