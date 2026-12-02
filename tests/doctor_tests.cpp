#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcessEnvironment>
#include <QTemporaryDir>
#include <QtTest>

#include "doctor.h"
#include "fakes.h"
#include "lock.h"

using namespace fixer;
using namespace fixer::test;

namespace {

const QString secretKey = "AIzaSy-doctor-sentinel-key-0123456789";

bool writeFile(const QString &path, const QByteArray &content) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    return file.write(content) == content.size();
}

// An empty file the notification check can find on PATH, as a stand-in for
// the real program.
bool writeExecutable(const QString &path) {
    if (!writeFile(path, QByteArray()))
        return false;
    return QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
}

// Every path under `root`, so a test can prove the doctor added nothing.
QStringList everythingUnder(const QString &root) {
    QStringList found;
    QDirIterator iterator(root, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
                          QDirIterator::Subdirectories);
    while (iterator.hasNext())
        found << iterator.next();
    found.sort();
    return found;
}

// One doctor run's world: a desktop, a keyring, a home folder and a PATH that
// is a private folder of stand-in programs.
struct World {
    FakeClock clock;
    FakeDesktop desktop{clock};
    FakeSecretStore secrets;
    TempHome home;
    QTemporaryDir bin;
    QProcessEnvironment environment;

    World() { environment.insert("PATH", bin.path()); }

    void addProgram(const QString &name) { QVERIFY(writeExecutable(bin.path() + "/" + name)); }
    void writeConfig(const QByteArray &json) { QVERIFY(writeFile(home.paths.configFile, json)); }
    void writeWindowConfig(const QByteArray &json) { QVERIFY(writeFile(home.paths.windowConfigFile, json)); }
    bool hasWindow = false;
    void writeAction(const QString &fileName, const QByteArray &text) {
        QVERIFY(writeFile(home.paths.actionsDir + "/" + fileName, text));
    }

    DoctorReport run() {
        DoctorDeps deps;
        deps.desktop = &desktop;
        deps.secrets = &secrets;
        deps.paths = home.paths;
        deps.environment = environment;
        deps.hasWindow = hasWindow;
        return runDoctor(deps);
    }
};

QList<DoctorCheck> checksWithId(const DoctorReport &report, const QString &id) {
    QList<DoctorCheck> found;
    for (const DoctorCheck &check : report.checks) {
        if (check.id == id)
            found << check;
    }
    return found;
}

// The single check with `id`; fails the test when there is not exactly one.
DoctorCheck onlyCheck(const DoctorReport &report, const QString &id) {
    const QList<DoctorCheck> found = checksWithId(report, id);
    if (found.size() != 1)
        return DoctorCheck{"missing-" + id, CheckLevel::Problem, QString("%1 checks").arg(found.size()), {}};
    return found.first();
}

QStringList idsOf(const DoctorReport &report) {
    QStringList ids;
    for (const DoctorCheck &check : report.checks)
        ids << check.id;
    return ids;
}

QString everythingPrinted(const DoctorReport &report) {
    return report.lines().join('\n') + QString::fromUtf8(QJsonDocument(report.toJson()).toJson());
}

DesktopCheck desktopCheck(const QString &id, CheckLevel level, const QString &message, const QString &hint = {}) {
    return DesktopCheck{id, level, message, hint};
}

} // namespace

class DoctorTests : public QObject {
    Q_OBJECT

private slots:
    void desktopChecksComeFirstUnchangedThenTheFixedOrder() {
        World world;
        world.desktop.checks = {
            desktopCheck("session", CheckLevel::Ok, "A Hyprland session."),
            desktopCheck("compositor", CheckLevel::Warning, "Hyprland 0.55.0 is older than tested.", "Update Hyprland."),
            desktopCheck("clipboard", CheckLevel::Problem, "wl-copy was not found.", "Install wl-clipboard."),
            desktopCheck("keys", CheckLevel::Ok, "Copy is code:54, paste is code:55."),
        };
        const DoctorReport report = world.run();

        QCOMPARE(idsOf(report), (QStringList{"session", "compositor", "clipboard", "keys", "keyring", "key", "config",
                                             "actions", "notifications", "window", "run"}));
        for (int index = 0; index < world.desktop.checks.size(); ++index) {
            const DesktopCheck &expected = world.desktop.checks.at(index);
            const DoctorCheck &actual = report.checks.at(index);
            QCOMPARE(actual.id, expected.id);
            QVERIFY(actual.level == expected.level);
            QCOMPARE(actual.message, expected.message);
            QCOMPARE(actual.hint, expected.hint);
        }
    }

    void keyInTheKeyringIsOkFromOneLookup() {
        World world;
        world.secrets.value = SecretLookup{SecretLookup::Source::Keyring, secretKey, std::nullopt};
        const DoctorReport report = world.run();

        QCOMPARE(world.secrets.lookups, 1);
        const DoctorCheck keyring = onlyCheck(report, "keyring");
        QVERIFY(keyring.level == CheckLevel::Ok);
        QCOMPARE(keyring.message, QString("The keyring answers."));
        const DoctorCheck key = onlyCheck(report, "key");
        QVERIFY(key.level == CheckLevel::Ok);
        QCOMPARE(key.message, QString("The Gemini key is in the keyring."));
        QVERIFY(key.hint.isEmpty());
    }

    void keyFromTheEnvironmentNeedsNoKeyring() {
        World world;
        world.secrets.value = SecretLookup{SecretLookup::Source::Environment, secretKey, std::nullopt};
        const DoctorReport report = world.run();

        const DoctorCheck keyring = onlyCheck(report, "keyring");
        QVERIFY(keyring.level == CheckLevel::Ok);
        QCOMPARE(keyring.message, QString("Not needed: the key comes from the environment."));
        const DoctorCheck key = onlyCheck(report, "key");
        QVERIFY(key.level == CheckLevel::Ok);
        QCOMPARE(key.message, QString("The Gemini key comes from GEMINI_API_KEY."));
    }

    void missingKeyIsAProblemWithTheHintToSetIt() {
        World world;
        world.secrets.value = SecretLookup{};
        const DoctorReport report = world.run();

        QVERIFY(onlyCheck(report, "keyring").level == CheckLevel::Ok);
        const DoctorCheck key = onlyCheck(report, "key");
        QVERIFY(key.level == CheckLevel::Problem);
        QCOMPARE(key.message, QString("No Gemini API key is set."));
        QCOMPARE(key.hint, QString("Run fixer key set."));
        QVERIFY(!report.ok());
    }

    void keyringErrorIsAProblemWithItsMessage() {
        World world;
        const QString message = "Fixer could not read the Gemini API key from the keyring: the collection is locked.";
        world.secrets.value = SecretLookup{SecretLookup::Source::None, {},
                                           Error{ErrorCode::Keyring, message, "the collection is locked"}};
        const DoctorReport report = world.run();

        QCOMPARE(world.secrets.lookups, 1);
        const DoctorCheck keyring = onlyCheck(report, "keyring");
        QVERIFY(keyring.level == CheckLevel::Problem);
        QCOMPARE(keyring.message, message);
        QCOMPARE(keyring.hint, QString("Unlock or install a keyring, or set GEMINI_API_KEY."));
        QVERIFY(onlyCheck(report, "key").level == CheckLevel::Problem);
        QVERIFY(!report.ok());
    }

    void keyringErrorDoesNotMatterWhenTheKeyComesFromTheEnvironment() {
        World world;
        world.secrets.value = SecretLookup{SecretLookup::Source::Environment, secretKey,
                                           Error{ErrorCode::Keyring, "The keyring is locked.", {}}};
        const DoctorReport report = world.run();

        const DoctorCheck keyring = onlyCheck(report, "keyring");
        QVERIFY(keyring.level == CheckLevel::Ok);
        QCOMPARE(keyring.message, QString("Not needed: the key comes from the environment."));
        QVERIFY(onlyCheck(report, "key").level == CheckLevel::Ok);
    }

    void theKeyNeverAppearsInTheOutput() {
        for (const SecretLookup::Source source : {SecretLookup::Source::Keyring, SecretLookup::Source::Environment}) {
            World world;
            world.secrets.value = SecretLookup{source, secretKey, std::nullopt};
            const DoctorReport report = world.run();
            QVERIFY(!everythingPrinted(report).contains(secretKey));
            QVERIFY(!everythingPrinted(report).contains("sentinel"));
        }
    }

    void missingConfigMeansTheDefaults() {
        World world;
        const DoctorCheck config = onlyCheck(world.run(), "config");
        QVERIFY(config.level == CheckLevel::Ok);
        QCOMPARE(config.message, QString("No config.json: the defaults apply."));
    }

    void validConfigIsOk() {
        World world;
        world.writeConfig("{\"retention_days\": 7, \"paste_settle_ms\": 300}");
        QVERIFY(onlyCheck(world.run(), "config").level == CheckLevel::Ok);
    }

    void configThatIsNotAnObjectIsAProblem() {
        World world;
        world.writeConfig("[1, 2]");
        const DoctorReport report = world.run();
        const DoctorCheck config = onlyCheck(report, "config");
        QVERIFY(config.level == CheckLevel::Problem);
        QCOMPARE(config.message, QString("config.json must be a JSON object."));
        QVERIFY(!report.ok());
    }

    void configValueOutOfRangeIsAProblemNamingTheKey() {
        World world;
        world.writeConfig("{\"retention_days\": 5}");
        const DoctorCheck config = onlyCheck(world.run(), "config");
        QVERIFY(config.level == CheckLevel::Problem);
        QVERIFY(config.message.contains("retention_days"));
    }

    void unknownConfigKeysAreAWarningNamingThem() {
        World world;
        world.writeConfig("{\"defualt_model\": \"x\", \"retention_days\": 30, \"colour\": 1}");
        const DoctorReport report = world.run();
        const DoctorCheck config = onlyCheck(report, "config");
        QVERIFY(config.level == CheckLevel::Warning);
        QVERIFY(config.message.contains("defualt_model"));
        QVERIFY(config.message.contains("colour"));
        QVERIFY(!config.message.contains("retention_days"));
        QVERIFY(report.ok());
    }

    void withoutAWindowFileTheConfigCheckIsOneLine() {
        World world;
        world.writeConfig("{}");
        QCOMPARE(checksWithId(world.run(), "config").size(), 1);
    }

    void aValidWindowFileIsOkBesideTheSettings() {
        World world;
        world.writeWindowConfig("{\n  // bigger text\n  \"font_size\": 15,\n}");
        const QList<DoctorCheck> config = checksWithId(world.run(), "config");
        QCOMPARE(config.size(), 2);
        QCOMPARE(config.at(0).message, QString("No config.json: the defaults apply."));
        QVERIFY(config.at(1).level == CheckLevel::Ok);
        QCOMPARE(config.at(1).message, QString("window.json is valid."));
    }

    void aMistakeInTheWindowFileIsOnlyAWarning() {
        World world;
        world.writeWindowConfig("{\"font_size\": \"huge\", \"colour\": 1}");
        const DoctorReport report = world.run();
        const QList<DoctorCheck> config = checksWithId(report, "config");
        QCOMPARE(config.size(), 3);
        QVERIFY(config.at(1).level == CheckLevel::Warning);
        QVERIFY(config.at(1).message.startsWith("window.json: font_size must be "));
        QCOMPARE(config.at(1).hint, QString("The window uses the defaults until this is corrected."));
        QVERIFY(config.at(2).level == CheckLevel::Warning);
        QCOMPARE(config.at(2).message, QString("window.json has unknown keys: colour."));
        // The window's settings never stop a run.
        QVERIFY(report.ok());
    }

    void aSettingsLinkThatLeadsNowhereIsAProblemNotTheDefaults() {
        World world;
        QDir().mkpath(QFileInfo(world.home.paths.configFile).absolutePath());
        QVERIFY(QFile::link(world.home.dir.path() + "/dotfiles/config.json", world.home.paths.configFile));
        const DoctorReport report = world.run();
        const DoctorCheck config = onlyCheck(report, "config");
        QVERIFY(config.level == CheckLevel::Problem);
        QCOMPARE(config.message, QString("config.json is a link that leads nowhere."));
        QVERIFY(!report.ok());
    }

    void aSettingsFolderThatIsALinkToNowhereIsAProblemToo() {
        // The whole of ~/.config/fixer linked into a place that is not there
        // today: neither file can be looked for, and "the defaults apply"
        // would be the wrong thing to say.
        World world;
        const QString folder = QFileInfo(world.home.paths.configFile).absolutePath();
        QDir().mkpath(QFileInfo(folder).absolutePath());
        QVERIFY(QFile::link(world.home.dir.path() + "/dotfiles/fixer", folder));
        const DoctorReport report = world.run();
        const QList<DoctorCheck> config = checksWithId(report, "config");
        QCOMPARE(config.size(), 2);
        QVERIFY(config.at(0).level == CheckLevel::Problem);
        QCOMPARE(config.at(0).message, "config.json cannot be read: " + folder + " is a link that leads nowhere.");
        QVERIFY(config.at(1).level == CheckLevel::Warning);
        QVERIFY(config.at(1).message.startsWith("window.json cannot be read: "));
        QVERIFY(!report.ok());
    }

    void anActionFileWithAnOddNameIsPrintedOnOneBoundedLine() {
        World world;
        world.writeAction("fine.txt", "Fix this: {text}");
        world.writeAction(QString::fromUtf8("bad\nok       actions        9 actions, 9 enabled.\x1b]0;t\x07.txt"),
                          "{text}");
        const DoctorReport report = world.run();
        for (const DoctorCheck &check : checksWithId(report, "actions")) {
            QVERIFY2(!check.message.contains('\n'), qPrintable(check.message));
            QVERIFY(!check.message.contains(QChar(0x1b)));
        }
        // One line per check and the last line: nothing was forged in between.
        QCOMPARE(report.lines().size(), report.checks.size() + 1 + int(std::count_if(report.checks.begin(), report.checks.end(), [](const DoctorCheck &check) { return !check.hint.isEmpty(); })));
    }

    void unknownKeysArePrintedBoundedAndOnOneLine() {
        World world;
        world.writeConfig("{\"\\u001b]0;title\\u0007bad\\nkey\": 1, \"" + QByteArray(300, 'k') + "\": 2}");
        const DoctorCheck config = onlyCheck(world.run(), "config");
        QVERIFY(config.level == CheckLevel::Warning);
        QVERIFY(!config.message.contains(QChar(0x1b)));
        QVERIFY(!config.message.contains('\n'));
        QVERIFY(!config.message.contains(QString(100, 'k')));
    }

    void aMisspeltRetentionIsSaidApartFromTheOtherUnknownKeys() {
        World world;
        world.writeConfig("{\"retention_day\": 0, \"colour\": 1}");
        const QList<DoctorCheck> config = checksWithId(world.run(), "config");
        QCOMPARE(config.size(), 2);
        QVERIFY(config.at(0).level == CheckLevel::Warning);
        QCOMPARE(config.at(0).message, QString("config.json has unknown keys: colour, retention_day."));
        QVERIFY(config.at(1).level == CheckLevel::Warning);
        QCOMPARE(config.at(1).message,
                 QString("config.json: retention_day looks like retention_days misspelt. Nothing is deleted from "
                         "history until it is corrected or removed."));
        QCOMPARE(config.at(1).hint, QString("Write the key as retention_days, or remove it."));
        // A warning: the runs work, so the report is still fine.
        QVERIFY(world.run().ok());

        // Any other unknown key gives the one line it always gave.
        world.writeConfig("{\"colour\": 1}");
        QCOMPARE(checksWithId(world.run(), "config").size(), 1);
        // And "{}" is a file, not a missing one.
        world.writeConfig("{}");
        QCOMPARE(onlyCheck(world.run(), "config").message, QString("config.json is valid."));
    }

    void aSyntaxErrorInTheSettingsNamesItsLine() {
        World world;
        world.writeConfig("{\n  \"retention_days\": 7\n  \"paste_settle_ms\": 300\n}");
        const DoctorCheck config = onlyCheck(world.run(), "config");
        QVERIFY(config.level == CheckLevel::Problem);
        QVERIFY2(config.message.startsWith("config.json is not valid JSON: ") && config.message.endsWith(" at line 3."),
                 qPrintable(config.message));
    }

    void catalogsOfTheUsersOwnAreCountedAndTheBrokenOnesNamed() {
        World world;
        QVERIFY(checksWithId(world.run(), "texts").isEmpty());

        QVERIFY(writeFile(world.home.paths.catalogsDir + "/ru.json", "{\n  // mine\n  \"Cancel\": \"Стоп\",\n}"));
        const DoctorCheck one = onlyCheck(world.run(), "texts");
        QVERIFY(one.level == CheckLevel::Ok);
        QCOMPARE(one.message, QString("1 catalog of your own in i18n."));

        QVERIFY(writeFile(world.home.paths.catalogsDir + "/de.json", "{\"Cancel\": \"Abbrechen\"\n \"x\": 1}"));
        QVERIFY(writeFile(world.home.paths.catalogsDir + "/words.json", "{}"));
        const DoctorReport report = world.run();
        const QList<DoctorCheck> texts = checksWithId(report, "texts");
        QCOMPARE(texts.size(), 2);
        QVERIFY(texts.at(0).level == CheckLevel::Warning);
        QVERIFY2(texts.at(0).message.startsWith("i18n/de.json is not valid JSON: ") && texts.at(0).message.endsWith(" at line 2."),
                 qPrintable(texts.at(0).message));
        QVERIFY(!texts.at(0).hint.isEmpty());
        QVERIFY(texts.at(1).message.startsWith("i18n/words.json is not named after a language"));
        // A catalog only changes words; it never stops Fixer.
        QVERIFY(report.ok());
        QVERIFY(!everythingPrinted(report).contains("Abbrechen"));
    }

    void theWindowProgramIsReportedEitherWay() {
        World world;
        const DoctorCheck without = onlyCheck(world.run(), "window");
        QVERIFY(without.level == CheckLevel::Warning);
        QCOMPARE(without.message, QString("This copy of Fixer has no window program."));
        QVERIFY(!without.hint.isEmpty());
        world.hasWindow = true;
        const DoctorCheck with = onlyCheck(world.run(), "window");
        QVERIFY(with.level == CheckLevel::Ok);
        QVERIFY(with.message.contains("fixer open"));
        QVERIFY(with.hint.isEmpty());
    }

    void unknownKeysBesideABadValueGiveBothLines() {
        World world;
        world.writeConfig("{\"colour\": 1, \"paste_settle_ms\": -4}");
        const QList<DoctorCheck> config = checksWithId(world.run(), "config");
        QCOMPARE(config.size(), 2);
        QVERIFY(config.at(0).level == CheckLevel::Problem);
        QVERIFY(config.at(0).message.contains("paste_settle_ms"));
        QVERIFY(config.at(1).level == CheckLevel::Warning);
        QVERIFY(config.at(1).message.contains("colour"));
    }

    void noActionsFolderIsAWarningAndNothingIsCreated() {
        World world;
        const DoctorCheck actions = onlyCheck(world.run(), "actions");
        QVERIFY(actions.level == CheckLevel::Warning);
        QCOMPARE(actions.message, QString("There are no actions yet."));
        QCOMPARE(actions.hint, QString("Run fixer actions to create the first one."));
        QVERIFY(!QFileInfo::exists(world.home.paths.actionsDir));
    }

    void emptyActionsFolderIsAWarning() {
        World world;
        QVERIFY(QDir().mkpath(world.home.paths.actionsDir));
        const DoctorCheck actions = onlyCheck(world.run(), "actions");
        QVERIFY(actions.level == CheckLevel::Warning);
        QCOMPARE(actions.message, QString("There are no actions yet."));
        QVERIFY(QDir(world.home.paths.actionsDir).isEmpty());
    }

    void actionsAreCountedWithTheEnabledOnes() {
        World world;
        world.writeAction("fix-grammar.txt", "Fix grammar: {text}\n");
        world.writeAction("translate.txt", "---\nname: Translate\nenabled: false\n---\nTranslate: {text}\n");
        world.writeAction("shorten.txt", "---\nname: Shorten\n---\nShorten: {text}\n");
        const DoctorCheck actions = onlyCheck(world.run(), "actions");
        QVERIFY(actions.level == CheckLevel::Ok);
        QCOMPARE(actions.message, QString("3 actions, 2 enabled."));
        QVERIFY(actions.hint.isEmpty());
    }

    void brokenActionFilesAreWarningsNamingFileAndLine() {
        World world;
        world.writeAction("fix-grammar.txt", "Fix grammar: {text}\n");
        world.writeAction("broken.txt", "---\nname: Broken\noutput: sideways\n---\nBody {text}\n");
        world.writeAction("bad_name.txt", "Prompt {text}\n");
        const DoctorReport report = world.run();

        const QList<DoctorCheck> actions = checksWithId(report, "actions");
        QCOMPARE(actions.size(), 3);
        QVERIFY(actions.at(0).level == CheckLevel::Ok);
        QCOMPARE(actions.at(0).message, QString("1 actions, 1 enabled."));

        QStringList problems;
        for (int index = 1; index < actions.size(); ++index) {
            QVERIFY(actions.at(index).level == CheckLevel::Warning);
            problems << actions.at(index).message;
        }
        problems.sort();
        QVERIFY2(problems.at(0).startsWith("bad_name.txt: "), qPrintable(problems.at(0)));
        QVERIFY(!problems.at(0).contains(", line "));
        QVERIFY2(problems.at(1).startsWith("broken.txt, line 3: "), qPrintable(problems.at(1)));
        QVERIFY(report.ok());
    }

    void onlyBrokenActionFilesAreCountedAsZero() {
        World world;
        world.writeAction("broken.txt", "---\nname: Broken\n");
        const QList<DoctorCheck> actions = checksWithId(world.run(), "actions");
        QCOMPARE(actions.size(), 2);
        QCOMPARE(actions.at(0).message, QString("0 actions, 0 enabled."));
        QVERIFY(actions.at(1).level == CheckLevel::Warning);
        QVERIFY(actions.at(1).message.startsWith("broken.txt"));
    }

    void omarchyNotificationsAreFoundWithButtons() {
        World world;
        world.addProgram("notify-send");
        world.addProgram("omarchy-notification-send");
        const DoctorCheck notifications = onlyCheck(world.run(), "notifications");
        QVERIFY(notifications.level == CheckLevel::Ok);
        QCOMPARE(notifications.message, QString("Notifications through omarchy-notification-send, with buttons."));
    }

    void notifySendIsFoundWithoutButtons() {
        World world;
        world.addProgram("notify-send");
        const DoctorCheck notifications = onlyCheck(world.run(), "notifications");
        QVERIFY(notifications.level == CheckLevel::Ok);
        QCOMPARE(notifications.message, QString("Notifications through notify-send, without buttons."));
    }

    void notificationProgramIsSearchedInEveryPathFolder() {
        World world;
        QTemporaryDir other;
        QVERIFY(writeExecutable(other.path() + "/notify-send"));
        world.environment.insert("PATH", world.bin.path() + "::" + other.path());
        const DoctorCheck notifications = onlyCheck(world.run(), "notifications");
        QCOMPARE(notifications.message, QString("Notifications through notify-send, without buttons."));
    }

    void noNotificationProgramIsAWarning() {
        World world;
        // A file that is not executable is not a program.
        QVERIFY(writeFile(world.bin.path() + "/notify-send", QByteArray()));
        QVERIFY(QFile::setPermissions(world.bin.path() + "/notify-send", QFileDevice::ReadOwner | QFileDevice::WriteOwner));
        const DoctorReport report = world.run();
        const DoctorCheck notifications = onlyCheck(report, "notifications");
        QVERIFY(notifications.level == CheckLevel::Warning);
        QCOMPARE(notifications.message, QString("No notification program was found."));
        QCOMPARE(notifications.hint, QString("Install libnotify."));
        QVERIFY(report.ok());
    }

    void emptyPathFindsNoProgramInsteadOfTheSystemOne() {
        World world;
        world.environment.insert("PATH", QString());
        QVERIFY(onlyCheck(world.run(), "notifications").level == CheckLevel::Warning);
        world.environment.remove("PATH");
        QVERIFY(onlyCheck(world.run(), "notifications").level == CheckLevel::Warning);
    }

    void noRunInProgress() {
        World world;
        const DoctorCheck run = onlyCheck(world.run(), "run");
        QVERIFY(run.level == CheckLevel::Ok);
        QCOMPARE(run.message, QString("No run is in progress."));
    }

    void runInProgressNamesItsAction() {
        World world;
        RunLock lock(world.home.paths);
        QVERIFY(lock.tryAcquire().state == RunLock::State::Acquired);
        lock.describe("Fix grammar", "history-id");

        const DoctorCheck run = onlyCheck(world.run(), "run");
        QVERIFY(run.level == CheckLevel::Ok);
        QCOMPARE(run.message, QString("A run is in progress: Fix grammar."));

        // Looking took nothing from the holder.
        QVERIFY(QFileInfo::exists(world.home.paths.lockFile));
        lock.release();
        QCOMPARE(onlyCheck(world.run(), "run").message, QString("No run is in progress."));
    }

    void doctorCreatesNoFile() {
        World world;
        world.secrets.value = SecretLookup{};
        const QStringList before = everythingUnder(world.home.dir.path());
        QVERIFY(before.isEmpty());
        world.run();
        QCOMPARE(everythingUnder(world.home.dir.path()), before);
        QVERIFY(everythingUnder(world.bin.path()).isEmpty());
    }

    void doctorLeavesExistingFilesAsTheyAre() {
        World world;
        world.writeConfig("{\"colour\": 1}");
        world.writeAction("fix-grammar.txt", "Fix grammar: {text}\n");
        const QStringList before = everythingUnder(world.home.dir.path());
        world.run();
        QCOMPARE(everythingUnder(world.home.dir.path()), before);
    }

    void okIsFalseExactlyWhenAProblemExists() {
        DoctorReport report;
        QVERIFY(report.ok());
        report.checks << DoctorCheck{"config", CheckLevel::Ok, "Fine.", {}};
        report.checks << DoctorCheck{"actions", CheckLevel::Warning, "Worth knowing.", "Do something."};
        QVERIFY(report.ok());
        report.checks << DoctorCheck{"key", CheckLevel::Problem, "Broken.", {}};
        QVERIFY(!report.ok());

        World world;
        world.writeAction("fix-grammar.txt", "Fix grammar: {text}\n");
        world.addProgram("notify-send");
        QVERIFY(world.run().ok());
        world.desktop.checks = {desktopCheck("session", CheckLevel::Problem, "This is not a Hyprland session.")};
        QVERIFY(!world.run().ok());
    }

    void linesAlignLevelIdAndHintAndEndWithTheNextStep() {
        DoctorReport report;
        report.checks << DoctorCheck{"compositor", CheckLevel::Ok, "Hyprland 0.56.2 with the Lua configuration.", {}};
        report.checks << DoctorCheck{"notifications", CheckLevel::Warning, "No notification program was found.",
                                     "Install libnotify."};
        QCOMPARE(report.lines(), (QStringList{
                                     "ok       compositor     Hyprland 0.56.2 with the Lua configuration.",
                                     "warning  notifications  No notification program was found.",
                                     "                        Install libnotify.",
                                     "Fixer is ready. Run fixer binds for the hotkey lines.",
                                 }));
    }

    void linesWithAProblemEndWithTheRequestToFixIt() {
        DoctorReport report;
        report.checks << DoctorCheck{"key", CheckLevel::Problem, "No Gemini API key is set.", "Run fixer key set."};
        QCOMPARE(report.lines(), (QStringList{
                                     "problem  key            No Gemini API key is set.",
                                     "                        Run fixer key set.",
                                     "Fix the problems above, then run fixer doctor again.",
                                 }));
    }

    void toJsonHasOkAndEveryCheckWithItsLevelWord() {
        DoctorReport report;
        report.checks << DoctorCheck{"session", CheckLevel::Ok, "A Hyprland session.", {}};
        report.checks << DoctorCheck{"actions", CheckLevel::Warning, "There are no actions yet.",
                                     "Run fixer actions to create the first one."};
        report.checks << DoctorCheck{"key", CheckLevel::Problem, "No Gemini API key is set.", "Run fixer key set."};
        const QJsonObject json = report.toJson();

        QCOMPARE(json.keys(), (QStringList{"checks", "ok"}));
        QCOMPARE(json.value("ok").toBool(true), false);
        const QJsonArray checks = json.value("checks").toArray();
        QCOMPARE(checks.size(), 3);
        const QStringList levels{"ok", "warning", "problem"};
        for (int index = 0; index < checks.size(); ++index) {
            const QJsonObject check = checks.at(index).toObject();
            QCOMPARE(check.keys(), (QStringList{"hint", "id", "level", "message"}));
            QCOMPARE(check.value("id").toString(), report.checks.at(index).id);
            QCOMPARE(check.value("level").toString(), levels.at(index));
            QCOMPARE(check.value("message").toString(), report.checks.at(index).message);
            QCOMPARE(check.value("hint").toString(), report.checks.at(index).hint);
        }

        report.checks.removeLast();
        QCOMPARE(report.toJson().value("ok").toBool(false), true);
    }
};

QTEST_GUILESS_MAIN(DoctorTests)
#include "doctor_tests.moc"
