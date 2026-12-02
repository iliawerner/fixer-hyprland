#include <QtTest>

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>

#include "config.h"
#include "jsonc.h"
#include "localizer.h"
#include "windowconfig.h"

#include <sys/stat.h>
#include <unistd.h>

using namespace fixer;

// The settings files as a person edits them: comments, trailing commas, the
// commented files of `fixer config init`, the window's settings and the
// user's own catalogs.

namespace {

void writeFile(const QString &path, const QByteArray &contents) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(contents), contents.size());
}

QJsonDocument parsed(const QByteArray &text) {
    return QJsonDocument::fromJson(withoutJsonComments(text));
}

Result<WindowConfig> loadWindowText(const QByteArray &json, QStringList *unknown = nullptr) {
    QTemporaryDir dir;
    const QString path = dir.filePath("window.json");
    writeFile(path, json);
    return WindowConfig::load(path, unknown);
}

Result<Config> loadConfigText(const QByteArray &json, QStringList *unknown = nullptr) {
    QTemporaryDir dir;
    const QString path = dir.filePath("config.json");
    writeFile(path, json);
    return Config::load(path, unknown);
}

// A template with every setting uncommented: the two slashes go from every
// line that holds a key. A setting is always exactly one line.
QString uncommented(const QString &text) {
    static const QRegularExpression setting("^(\\s*)// (\"[a-z_0-9]+\": .*)$");
    QStringList lines;
    for (const QString &line : text.split('\n')) {
        const QRegularExpressionMatch match = setting.match(line);
        lines << (match.hasMatch() ? match.captured(1) + match.captured(2) : line);
    }
    return lines.join('\n');
}

QJsonObject valuesOf(const QList<SettingInfo> &settings) {
    QJsonObject object;
    for (const SettingInfo &setting : settings)
        object.insert(setting.key, setting.value);
    return object;
}

} // namespace

class SettingsTests : public QObject {
    Q_OBJECT

private slots:
    // ---- Comments and trailing commas ----

    void lineAndBlockCommentsBecomeSpaces() {
        const QByteArray text = "{ // one\n  \"a\": 1, /* two\n three */ \"b\": 2\n}";
        const QByteArray stripped = withoutJsonComments(text);
        QCOMPARE(stripped.size(), text.size());
        QCOMPARE(stripped.count('\n'), text.count('\n'));
        QVERIFY(!stripped.contains("one"));
        QVERIFY(!stripped.contains("three"));
        const QJsonObject object = QJsonDocument::fromJson(stripped).object();
        QCOMPARE(object.value("a").toInt(), 1);
        QCOMPARE(object.value("b").toInt(), 2);
    }

    void aStringKeepsWhatLooksLikeAComment() {
        const QJsonObject object = parsed("{\"url\": \"http://x/*y*/\", \"q\": \"a \\\" // b\"}").object();
        QCOMPARE(object.value("url").toString(), QString("http://x/*y*/"));
        QCOMPARE(object.value("q").toString(), QString("a \" // b"));
    }

    void trailingCommasAreDropped() {
        const QJsonObject object = parsed("{\"list\": [1, 2, ], \"more\": {\"a\": 1,},\n}").object();
        QCOMPARE(object.value("list").toArray().size(), 2);
        QCOMPARE(object.value("more").toObject().value("a").toInt(), 1);
    }

    void aTrailingCommaBeforeACommentIsDroppedToo() {
        const QJsonObject object = parsed("{\n  \"a\": 1, // the last one\n  // \"b\": 2,\n}").object();
        QCOMPARE(object.size(), 1);
        QCOMPARE(object.value("a").toInt(), 1);
    }

    void aCommaInsideAStringStays() {
        QCOMPARE(parsed("{\"a\": \",}\"}").object().value("a").toString(), QString(",}"));
    }

    void aCommaBetweenValuesStays() {
        // Only a comma right before a closing bracket goes; this one is a
        // real mistake and must still be one.
        QVERIFY(parsed("{\"a\": 1,, \"b\": 2}").isNull());
    }

    void anUnfinishedCommentHidesTheRest() {
        QVERIFY(parsed("{\"a\": 1 /* never closed }").isNull());
    }

    // ---- Reading a settings file ----

    void aMissingFileIsAnEmptyObject() {
        QTemporaryDir dir;
        const Result<QJsonObject> read = readSettingsFile(dir.filePath("none.json"), "none.json");
        QVERIFY(read.ok());
        QVERIFY(read.value().isEmpty());
    }

    void aByteOrderMarkIsAccepted() {
        QTemporaryDir dir;
        writeFile(dir.filePath("a.json"), "\xEF\xBB\xBF{\"a\": 1}");
        const Result<QJsonObject> read = readSettingsFile(dir.filePath("a.json"), "a.json");
        QVERIFY(read.ok());
        QCOMPARE(read.value().value("a").toInt(), 1);
    }

    void aMistakeIsReportedWithItsLineAndWithoutTheText() {
        QTemporaryDir dir;
        writeFile(dir.filePath("a.json"), "{\n  // fine\n  \"secret_word\": 1\n  \"b\": 2\n}");
        const Result<QJsonObject> read = readSettingsFile(dir.filePath("a.json"), "a.json");
        QVERIFY(!read.ok());
        QCOMPARE(read.error().code, ErrorCode::Usage);
        // The line is in the sentence everybody prints, not only in the detail.
        QVERIFY2(read.error().message.startsWith("a.json is not valid JSON: "), qPrintable(read.error().message));
        QVERIFY2(read.error().message.endsWith(" at line 4."), qPrintable(read.error().message));
        QVERIFY2(read.error().detail.endsWith("at line 4"), qPrintable(read.error().detail));
        QVERIFY(!read.error().message.contains("secret_word"));
        QVERIFY(!read.error().detail.contains("secret_word"));
    }

    void onlyAnOrdinaryFileOfASaneSizeIsRead() {
        QTemporaryDir dir;
        QString problem;

        // A folder, a named pipe and a link to a device are never opened:
        // opening the pipe would wait for a writer that never comes.
        QVERIFY(QDir().mkpath(dir.filePath("folder.json")));
        QVERIFY(!readSmallFile(dir.filePath("folder.json"), 100, &problem));
        QCOMPARE(problem, QString("is not an ordinary file"));
        QCOMPARE(::mkfifo(QFile::encodeName(dir.filePath("pipe.json")).constData(), 0600), 0);
        QVERIFY(!readSmallFile(dir.filePath("pipe.json"), 100, &problem));
        QCOMPARE(problem, QString("is not an ordinary file"));
        QVERIFY(QFile::link("/dev/zero", dir.filePath("zero.json")));
        QVERIFY(!readSmallFile(dir.filePath("zero.json"), 100, &problem));
        QCOMPARE(problem, QString("is not an ordinary file"));
        QVERIFY(!readSmallFile(dir.filePath("none.json"), 100, &problem));

        writeFile(dir.filePath("exact.json"), QByteArray(100, 'x'));
        QCOMPARE(readSmallFile(dir.filePath("exact.json"), 100, &problem).value().size(), 100);
        writeFile(dir.filePath("big.json"), QByteArray(101, 'x'));
        QVERIFY(!readSmallFile(dir.filePath("big.json"), 100, &problem));
        QCOMPARE(problem, QString("is larger than 100 bytes"));

        // Through the settings reader each becomes a sentence about the file.
        const Result<QJsonObject> pipe = readSettingsFile(dir.filePath("pipe.json"), "config.json");
        QVERIFY(!pipe.ok());
        QCOMPARE(pipe.error().message, QString("config.json is not an ordinary file."));
        writeFile(dir.filePath("huge.json"), "{\"a\": \"" + QByteArray(1024 * 1024, 'x') + "\"}");
        const Result<QJsonObject> huge = readSettingsFile(dir.filePath("huge.json"), "config.json");
        QVERIFY(!huge.ok());
        QCOMPARE(huge.error().message, QString("config.json is larger than one megabyte."));
        const Result<Config> loaded = Config::load(dir.filePath("pipe.json"));
        QVERIFY(!loaded.ok());
    }

    void aValueThatIsNotAnObjectIsAnError() {
        QTemporaryDir dir;
        writeFile(dir.filePath("a.json"), "[1, 2]");
        const Result<QJsonObject> read = readSettingsFile(dir.filePath("a.json"), "a.json");
        QVERIFY(!read.ok());
        QCOMPARE(read.error().message, QString("a.json must be a JSON object."));
        QCOMPARE(read.error().detail, QString("The top-level value is not an object."));
    }

    void aLinkThatLeadsNowhereIsNotAMissingFile() {
        // Settings kept as a link into a folder that is not there today: what
        // they say is unknown, and that must not turn into "the defaults",
        // which would delete history the owner meant to keep.
        QTemporaryDir dir;
        const QString dangling = dir.filePath("config.json");
        QVERIFY(QFile::link(dir.filePath("dotfiles/config.json"), dangling));
        QVERIFY(!QFileInfo::exists(dangling));
        QVERIFY(isThere(dangling));
        const Result<Config> loaded = Config::load(dangling);
        QVERIFY(!loaded.ok());
        QCOMPARE(loaded.error().message, QString("config.json is a link that leads nowhere."));

        const QString circle = dir.filePath("window.json");
        QVERIFY(QFile::link(circle, circle));
        QVERIFY(isThere(circle));
        const Result<WindowConfig> window = WindowConfig::load(circle);
        QVERIFY(!window.ok());
        QCOMPARE(window.error().message, QString("window.json is a link that leads nowhere."));

        // A link that leads somewhere is read like the file it leads to.
        writeFile(dir.filePath("real.json"), "{\"retention_days\": 7}");
        QVERIFY(QFile::link(dir.filePath("real.json"), dir.filePath("linked.json")));
        const Result<Config> linked = Config::load(dir.filePath("linked.json"));
        QVERIFY(linked.ok());
        QCOMPARE(linked.value().retentionDays, 7);
        QVERIFY(!isThere(dir.filePath("nothing.json")));
    }

    void aSettingsFolderThatIsALinkToNowhereIsNotAMissingFileEither() {
        // GNU stow links whole folders: ~/.config/fixer itself is then a link
        // into the dotfiles, and when those are not mounted the settings file
        // does not exist in any way a program can see. That is still not "no
        // settings": nobody knows what they say.
        QTemporaryDir dir;
        const QString folder = dir.filePath("config/fixer");
        QVERIFY(QDir().mkpath(dir.filePath("config")));
        QVERIFY(QFile::link(dir.filePath("dotfiles/fixer"), folder));
        const QString file = folder + "/config.json";
        QVERIFY(!isThere(file));
        QCOMPARE(lookProblem(file), folder + " is a link that leads nowhere");
        const Result<Config> loaded = Config::load(file);
        QVERIFY(!loaded.ok());
        QCOMPARE(loaded.error().code, ErrorCode::Usage);
        QCOMPARE(loaded.error().message, "config.json cannot be read: " + folder + " is a link that leads nowhere.");
        const Result<WindowConfig> window = WindowConfig::load(folder + "/window.json");
        QVERIFY(!window.ok());
        QVERIFY(window.error().message.startsWith("window.json cannot be read: "));

        // The link may be higher up still, and may lead in a circle.
        QTemporaryDir higher;
        QVERIFY(QFile::link(higher.filePath("nowhere"), higher.filePath("config")));
        QVERIFY(!Config::load(higher.filePath("config/fixer/config.json")).ok());
        QVERIFY(QFile::link(higher.filePath("circle"), higher.filePath("circle")));
        QVERIFY(!Config::load(higher.filePath("circle/fixer/config.json")).ok());

        // Once the link leads somewhere again, the settings are read as ever.
        writeFile(dir.filePath("dotfiles/fixer/config.json"), "{\"retention_days\": 0}");
        const Result<Config> mounted = Config::load(file);
        QVERIFY(mounted.ok());
        QCOMPARE(mounted.value().retentionDays, 0);
    }

    void whatIsPlainlyMissingIsNoProblem() {
        QTemporaryDir dir;
        // No file in a folder that is there; no folder at all; a file that is there.
        QVERIFY(lookProblem(dir.filePath("config.json")).isEmpty());
        QVERIFY(lookProblem(dir.filePath("a/b/c/config.json")).isEmpty());
        QVERIFY(Config::load(dir.filePath("a/b/c/config.json")).ok());
        writeFile(dir.filePath("here.json"), "{}");
        QVERIFY(lookProblem(dir.filePath("here.json")).isEmpty());

        // A file where a folder should be.
        writeFile(dir.filePath("fixer"), "not a folder");
        QCOMPARE(lookProblem(dir.filePath("fixer/config.json")), dir.filePath("fixer") + " is not a folder");
        const Result<Config> loaded = Config::load(dir.filePath("fixer/config.json"));
        QVERIFY(!loaded.ok());
        QVERIFY(loaded.error().message.endsWith(" is not a folder."));

        // A folder that may not be looked into (not as root, who may always look).
        if (::geteuid() != 0) {
            const QString closed = dir.filePath("closed");
            QVERIFY(QDir().mkpath(closed + "/fixer"));
            QVERIFY(QFile::setPermissions(closed, QFile::Permissions()));
            const QString problem = lookProblem(closed + "/fixer/config.json");
            const bool refused = !Config::load(closed + "/fixer/config.json").ok();
            QFile::setPermissions(closed, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
            QVERIFY2(problem.contains("cannot be looked at"), qPrintable(problem));
            QVERIFY(refused);
        }
    }

    void configJsonMayCarryCommentsAndTrailingCommas() {
        const Result<Config> loaded =
            loadConfigText("{\n  // a week is enough\n  \"retention_days\": 7,\n  /* \"paste_settle_ms\": 900, */\n}");
        QVERIFY2(loaded.ok(), qPrintable(loaded.ok() ? QString() : loaded.error().message));
        QCOMPARE(loaded.value().retentionDays, 7);
        QCOMPARE(loaded.value().pasteSettleMs, Config{}.pasteSettleMs);
    }

    // ---- What decides whether history is cleaned up ----

    void aFileWithNothingInItIsAMistakeAndNotTheDefaults_data() {
        QTest::addColumn<QByteArray>("text");
        QTest::newRow("empty") << QByteArray("");
        QTest::newRow("blank") << QByteArray("  \n\t\n");
        QTest::newRow("a comment only") << QByteArray("// nothing yet\n");
        QTest::newRow("everything commented out") << QByteArray("/* {\"retention_days\": 0} */\n");
        QTest::newRow("a byte order mark only") << QByteArray("\xEF\xBB\xBF");
        QTest::newRow("null") << QByteArray("null");
        QTest::newRow("a list") << QByteArray("[]");
        QTest::newRow("a number") << QByteArray("30");
        QTest::newRow("a string") << QByteArray("\"retention_days\"");
        QTest::newRow("cut off while it was written") << QByteArray("{\n  \"retention_days\": 0");
    }
    void aFileWithNothingInItIsAMistakeAndNotTheDefaults() {
        // An editor that died while saving, or a file emptied by accident,
        // says nothing about how long history is to be kept. Only "{}" (and
        // no file at all) means the defaults.
        QFETCH(QByteArray, text);
        static const QRegularExpression expected(
            "\\A(config|window)\\.json (is not valid JSON: .+ at line [0-9]+\\.|must be a JSON object\\.)\\z");
        const Result<Config> loaded = loadConfigText(text);
        QVERIFY(!loaded.ok());
        QCOMPARE(loaded.error().code, ErrorCode::Usage);
        QVERIFY2(expected.match(loaded.error().message).hasMatch(), qPrintable(loaded.error().message));
        const Result<WindowConfig> window = loadWindowText(text);
        QVERIFY(!window.ok());
        QVERIFY2(expected.match(window.error().message).hasMatch(), qPrintable(window.error().message));
    }

    void anEmptyObjectIsTheDefaultsAndIsNotAMissingFile() {
        QTemporaryDir dir;
        const QString path = dir.filePath("config.json");
        bool missing = false;
        QVERIFY(readSettingsFile(path, "config.json", &missing).ok());
        QVERIFY(missing);
        const Result<Config> none = Config::load(path);
        QVERIFY(none.ok());
        QVERIFY(none.value().fileMissing);

        writeFile(path, "{\n  // nothing set\n}\n");
        missing = true;
        QVERIFY(readSettingsFile(path, "config.json", &missing).ok());
        QVERIFY(!missing);
        const Result<Config> empty = Config::load(path);
        QVERIFY(empty.ok());
        QVERIFY(!empty.value().fileMissing);
        QCOMPARE(empty.value().retentionDays, Config{}.retentionDays);

        // A file that cannot be read is neither: it is an error.
        missing = true;
        writeFile(path, "{");
        QVERIFY(!readSettingsFile(path, "config.json", &missing).ok());
        QVERIFY(!missing);
        // A Config made in code is nobody's missing file.
        QVERIFY(!Config{}.fileMissing);
        QVERIFY(Config{}.retentionLookalike.isEmpty());
    }

    void aKeyThatReadsLikeTheRetentionIsNoticed_data() {
        QTest::addColumn<QString>("key");
        QTest::addColumn<bool>("lookalike");
        QTest::newRow("singular") << "retention_day" << true;
        QTest::newRow("camel case") << "retentionDays" << true;
        QTest::newRow("capitals and a dash") << "RETENTION-DAYS" << true;
        QTest::newRow("no underscore") << "retentiondays" << true;
        QTest::newRow("a space at the end") << "retention_days " << true;
        QTest::newRow("half the name") << "retention" << true;
        QTest::newRow("s for t") << "retension_days" << true;
        QTest::newRow("a letter too many") << "rentention_days" << true;
        QTest::newRow("two slips") << "retenton_day" << true;
        QTest::newRow("letters swapped") << "retnetion_days" << true;
        QTest::newRow("another word for it") << "history_days" << true;
        QTest::newRow("keep") << "keep_days" << true;
        QTest::newRow("retain") << "retain_history" << true;
        QTest::newRow("something else") << "theme" << false;
        QTest::newRow("colour") << "colour" << false;
        QTest::newRow("another setting misspelt") << "paste_setle_ms" << false;
        QTest::newRow("the model misspelt") << "default_modle" << false;
        QTest::newRow("the window's setting") << "history_limit" << false;
        QTest::newRow("one letter") << "r" << false;
        QTest::newRow("no letters") << "__" << false;
        QTest::newRow("far too long") << QString(200, 'd') + "days" << false;
    }
    void aKeyThatReadsLikeTheRetentionIsNoticed() {
        QFETCH(QString, key);
        QFETCH(bool, lookalike);
        QTemporaryDir dir;
        const QString path = dir.filePath("config.json");
        writeFile(path, QJsonDocument(QJsonObject{{key, 0}, {"paste_settle_ms", 300}}).toJson());
        QStringList unknown;
        const Result<Config> loaded = Config::load(path, &unknown);
        QVERIFY2(loaded.ok(), qPrintable(loaded.ok() ? QString() : loaded.error().message));
        // Unknown keys never stop a run and never change another setting.
        QCOMPARE(unknown, QStringList{key});
        QCOMPARE(loaded.value().pasteSettleMs, 300);
        QCOMPARE(loaded.value().retentionDays, 30);
        QCOMPARE(loaded.value().retentionLookalike, lookalike ? key : QString());
        QCOMPARE(loaded.value().retentionWarning().isEmpty(), !lookalike);
        // The same without anyone asking for the unknown keys.
        QCOMPARE(Config::load(path).value().retentionLookalike, lookalike ? key : QString());
        const QDateTime later = QDateTime::currentDateTimeUtc().addDays(1);
        QCOMPARE(retentionIsKnown(loaded.value(), path, later), !lookalike);
    }

    void theWarningAboutTheRetentionIsOneBoundedLine() {
        QTemporaryDir dir;
        const QString path = dir.filePath("config.json");
        writeFile(path, "{\"retention_days\": 7, \"retention\\u001b[31m\\ndays " + QByteArray(30, 'x') + "\": 90}");
        const Result<Config> loaded = Config::load(path);
        QVERIFY(loaded.ok());
        // The right key is in effect, and beside it one that says otherwise:
        // which of the two its owner meant is in doubt all the same.
        QCOMPARE(loaded.value().retentionDays, 7);
        const QString warning = loaded.value().retentionWarning();
        QVERIFY2(warning.startsWith("config.json: retention"), qPrintable(warning));
        QVERIFY(warning.endsWith(" looks like retention_days misspelt. Nothing is deleted from history until it is "
                                 "corrected or removed."));
        QVERIFY(!warning.contains('\n'));
        QVERIFY(!warning.contains(QChar(0x1b)));
        QVERIFY(warning.size() < 200);
        QVERIFY(!retentionIsKnown(loaded.value(), path, QDateTime::currentDateTimeUtc().addDays(1)));
    }

    void withoutAFileTheRetentionIsKnownOnceItsFolderIsQuiet() {
        QTemporaryDir dir;
        const QString folder = dir.filePath("fixer");
        const QString path = folder + "/config.json";
        QVERIFY(QDir().mkpath(folder));
        const QDateTime changed = QFileInfo(folder).lastModified();
        QVERIFY(changed.isValid());

        const Config none = Config::load(path).value();
        QVERIFY(none.fileMissing);
        // An editor that saves by moving the old file away, or stow putting a
        // link back, changes the folder: for ten seconds after that nobody
        // can say that the file is missing for good.
        QVERIFY(!retentionIsKnown(none, path, changed));
        QVERIFY(!retentionIsKnown(none, path, changed.addSecs(9)));
        QVERIFY(retentionIsKnown(none, path, changed.addSecs(10)));
        QVERIFY(retentionIsKnown(none, path, changed.addDays(3)));
        // A clock that was set back says nothing either.
        QVERIFY(!retentionIsKnown(none, path, changed.addSecs(-3600)));

        // The file shows up after it was read as missing: it was being saved.
        writeFile(path, "{\"retention_days\": 0}");
        QVERIFY(!retentionIsKnown(none, path, changed.addDays(3)));
        // Read now, it is known at once, however fresh the folder is.
        const Config read = Config::load(path).value();
        QVERIFY(!read.fileMissing);
        QCOMPARE(read.retentionDays, 0);
        QVERIFY(retentionIsKnown(read, path, QFileInfo(folder).lastModified()));
        // So is a link that leads nowhere, which is not a missing file.
        QVERIFY(QFile::remove(path));
        QVERIFY(QFile::link(dir.filePath("dotfiles/config.json"), path));
        QVERIFY(!retentionIsKnown(none, path, changed.addDays(3)));

        // A Config made in code is taken at its word.
        QVERIFY(retentionIsKnown(Config{}, dir.filePath("no/such/config.json"), changed.addSecs(-3600)));
    }

    void withoutAFolderTheNearestOneAboveIsTheOneThatCounts() {
        QTemporaryDir dir;
        const QString path = dir.filePath("config/fixer/config.json");
        const Config none = Config::load(path).value();
        QVERIFY(none.fileMissing);
        const QDateTime changed = QFileInfo(dir.path()).lastModified();
        QVERIFY(!retentionIsKnown(none, path, changed.addSecs(5)));
        QVERIFY(retentionIsKnown(none, path, changed.addSecs(15)));
        // stow -R takes the link of the whole folder away and puts it back:
        // that changes the folder above.
        QVERIFY(QDir().mkpath(dir.filePath("config")));
        const QDateTime again = QFileInfo(dir.filePath("config")).lastModified();
        QVERIFY(!retentionIsKnown(none, path, again.addSecs(5)));
        QVERIFY(retentionIsKnown(none, path, again.addSecs(15)));
    }

    // ---- The commented files ----

    void settingTextWritesValuesAsJson() {
        QCOMPARE(settingText(QJsonValue("auto")), QString("\"auto\""));
        QCOMPARE(settingText(QJsonValue(30)), QString("30"));
        QCOMPARE(settingText(QJsonValue(true)), QString("true"));
        QCOMPARE(settingText(QJsonArray{"J", "Down"}), QString("[\"J\", \"Down\"]"));
        QCOMPARE(settingText(QJsonArray{}), QString("[]"));
        QCOMPARE(settingText(QJsonValue("a \"b\"")), QString("\"a \\\"b\\\"\""));
    }

    void theSettingsTemplateIsAllCommentsAndGivesTheDefaults() {
        const QString text = settingsTemplate({"Intro.", "", "More."}, Config{}.describe());
        QVERIFY(text.startsWith("// Intro.\n//\n// More.\n{\n"));
        QVERIFY(text.endsWith("}\n"));
        // Every setting is exactly one line, the long list included, so that
        // uncommenting one line can never leave half a value behind.
        static const QRegularExpression settingLine("^    // \"([a-z_0-9]+)\": .*,$");
        QStringList keys;
        for (const QString &line : text.split('\n')) {
            const QRegularExpressionMatch match = settingLine.match(line);
            if (match.hasMatch())
                keys << match.captured(1);
            else
                QVERIFY2(line.size() <= 80, qPrintable(line));
        }
        QStringList expected;
        for (const SettingInfo &info : Config{}.describe())
            expected << info.key;
        QCOMPARE(keys, expected);

        QStringList unknown;
        const Result<Config> asWritten = loadConfigText(text.toUtf8(), &unknown);
        QVERIFY2(asWritten.ok(), qPrintable(asWritten.ok() ? QString() : asWritten.error().detail));
        QVERIFY(unknown.isEmpty());
        QCOMPARE(valuesOf(asWritten.value().describe()), valuesOf(Config{}.describe()));
    }

    void theSettingsTemplateWithEveryLineUncommentedStillGivesTheDefaults() {
        const QString text = uncommented(settingsTemplate({"Intro."}, Config{}.describe()));
        QStringList unknown;
        const Result<Config> loaded = loadConfigText(text.toUtf8(), &unknown);
        QVERIFY2(loaded.ok(), qPrintable(loaded.ok() ? QString() : loaded.error().message + loaded.error().detail));
        QVERIFY(unknown.isEmpty());
        // Every key was really read from the file, the long list included.
        QCOMPARE(valuesOf(loaded.value().describe()), valuesOf(Config{}.describe()));
        QCOMPARE(loaded.value().terminalClasses, Config::defaultTerminalClasses());
        const QJsonObject object = parsed(text.toUtf8()).object();
        QCOMPARE(object.size(), Config{}.describe().size());
    }

    void uncommentingAnyOneLineChangesNothingAndBreaksNothing() {
        // The promise of the file's own first lines, tried on every setting.
        for (const bool window : {false, true}) {
            const QString text = window ? settingsTemplate({"Intro."}, WindowConfig{}.describe())
                                        : settingsTemplate({"Intro."}, Config{}.describe());
            const QStringList lines = text.split('\n');
            int tried = 0;
            for (qsizetype index = 0; index < lines.size(); ++index) {
                if (!lines.at(index).startsWith("    // \""))
                    continue;
                QStringList changed = lines;
                changed[index] = "    " + lines.at(index).mid(7);
                QStringList unknown;
                const QByteArray json = changed.join('\n').toUtf8();
                const bool ok = window ? loadWindowText(json, &unknown).ok() : loadConfigText(json, &unknown).ok();
                QVERIFY2(ok, qPrintable(lines.at(index)));
                QVERIFY2(unknown.isEmpty(), qPrintable(lines.at(index)));
                ++tried;
            }
            QCOMPARE(tried, int(window ? WindowConfig{}.describe().size() : Config{}.describe().size()));
        }
    }

    void theWindowTemplateRoundTripsBothWays() {
        const QString text = settingsTemplate({"Intro."}, WindowConfig{}.describe());
        QStringList unknown;
        const Result<WindowConfig> asWritten = loadWindowText(text.toUtf8(), &unknown);
        QVERIFY2(asWritten.ok(), qPrintable(asWritten.ok() ? QString() : asWritten.error().detail));
        QVERIFY(unknown.isEmpty());
        QCOMPARE(valuesOf(asWritten.value().describe()), valuesOf(WindowConfig{}.describe()));

        const QString open = uncommented(text);
        const Result<WindowConfig> loaded = loadWindowText(open.toUtf8(), &unknown);
        QVERIFY2(loaded.ok(), qPrintable(loaded.ok() ? QString() : loaded.error().message + loaded.error().detail));
        QVERIFY(unknown.isEmpty());
        QCOMPARE(valuesOf(loaded.value().describe()), valuesOf(WindowConfig{}.describe()));
        QCOMPARE(parsed(open.toUtf8()).object().size(), WindowConfig{}.describe().size());
    }

    void everySettingHasADescriptionThatIsNotMistakenForASetting() {
        static const QRegularExpression setting("^\"[a-z_0-9]+\": ");
        for (const QList<SettingInfo> &settings : {Config{}.describe(), WindowConfig{}.describe()}) {
            for (const SettingInfo &info : settings) {
                QVERIFY2(!info.description.isEmpty(), qPrintable(info.key));
                QVERIFY2(!setting.match(info.description).hasMatch(), qPrintable(info.key));
                QVERIFY2(info.value == info.defaultValue, qPrintable(info.key));
            }
        }
    }

    void aChangedSettingShowsItsValueBesideTheDefault() {
        const Result<Config> loaded = loadConfigText("{\"retention_days\": 90}");
        QVERIFY(loaded.ok());
        for (const SettingInfo &info : loaded.value().describe()) {
            if (info.key == "retention_days") {
                QCOMPARE(info.value.toInt(), 90);
                QCOMPARE(info.defaultValue.toInt(), 30);
            } else {
                QVERIFY2(info.value == info.defaultValue, qPrintable(info.key));
            }
        }
    }

    // ---- window.json ----

    void aMissingWindowFileGivesTheDefaults() {
        QTemporaryDir dir;
        const Result<WindowConfig> loaded = WindowConfig::load(dir.filePath("window.json"));
        QVERIFY(loaded.ok());
        QVERIFY(loaded.value().fontFamily.isEmpty());
        QCOMPARE(loaded.value().fontSize, 0);
        QCOMPARE(loaded.value().radius, -1);
        QCOMPARE(loaded.value().borderWidth, 1);
        QCOMPARE(loaded.value().listWidth, 46);
        QCOMPARE(loaded.value().historyLimit, 1000);
        QVERIFY(loaded.value().colors.isEmpty());
        QVERIFY(loaded.value().keys.isEmpty());
        QCOMPARE(loaded.value().keysFor("next"), (QStringList{"J", "Down"}));
        QCOMPARE(loaded.value().keysFor("quit"), (QStringList{"Q"}));
        QVERIFY(loaded.value().keysFor("no_such_command").isEmpty());
    }

    void windowSettingsAreRead() {
        const Result<WindowConfig> loaded = loadWindowText(
            "{\"font_family\": \"Iosevka\", \"font_size\": 15, \"radius\": 6, \"border_width\": 2, "
            "\"list_width\": 60, \"history_limit\": 50, \"time_format\": \"H:mm:ss\", \"date_format\": \"dd.MM\", "
            "\"detail_format\": \"yyyy-MM-dd HH:mm\", "
            "\"color_accent\": \"#FF8800\", \"color_dim\": \"muted\", \"color_border\": \"#abc\", "
            "\"key_quit\": [\"Q\", \"Ctrl+W\"], \"key_help\": \"F1\", \"key_reload\": []}");
        QVERIFY2(loaded.ok(), qPrintable(loaded.ok() ? QString() : loaded.error().message));
        const WindowConfig &config = loaded.value();
        QCOMPARE(config.fontFamily, QString("Iosevka"));
        QCOMPARE(config.fontSize, 15);
        QCOMPARE(config.radius, 6);
        QCOMPARE(config.borderWidth, 2);
        QCOMPARE(config.listWidth, 60);
        QCOMPARE(config.historyLimit, 50);
        QCOMPARE(config.timeFormat, QString("H:mm:ss"));
        QCOMPARE(config.dateFormat, QString("dd.MM"));
        QCOMPARE(config.detailFormat, QString("yyyy-MM-dd HH:mm"));
        QCOMPARE(config.colors.value("accent"), QString("#FF8800"));
        QCOMPARE(config.colors.value("dim"), QString("muted"));
        QCOMPARE(config.colors.value("border"), QString("#abc"));
        QVERIFY(!config.colors.contains("background"));
        QCOMPARE(config.keysFor("quit"), (QStringList{"Q", "Ctrl+W"}));
        QCOMPARE(config.keysFor("help"), (QStringList{"F1"}));
        // An empty list is a decision, not a missing key: the command has no key.
        QVERIFY(config.keys.contains("reload"));
        QVERIFY(config.keysFor("reload").isEmpty());
        QCOMPARE(config.keysFor("next"), (QStringList{"J", "Down"}));
    }

    void autoMeansTheDefaultEverywhereItIsAllowed() {
        const Result<WindowConfig> loaded = loadWindowText(
            "{\"font_family\": \"auto\", \"font_size\": \"auto\", \"radius\": \"auto\", \"color_accent\": \"auto\"}");
        QVERIFY(loaded.ok());
        QVERIFY(loaded.value().fontFamily.isEmpty());
        QCOMPARE(loaded.value().fontSize, 0);
        QCOMPARE(loaded.value().radius, -1);
        QVERIFY(loaded.value().colors.isEmpty());
    }

    void badWindowValuesAreErrorsNamingTheKey_data() {
        QTest::addColumn<QByteArray>("json");
        QTest::addColumn<QString>("key");
        QTest::newRow("font size text") << QByteArray("{\"font_size\": \"big\"}") << "font_size";
        QTest::newRow("font size small") << QByteArray("{\"font_size\": 2}") << "font_size";
        QTest::newRow("font size fraction") << QByteArray("{\"font_size\": 12.5}") << "font_size";
        QTest::newRow("font family number") << QByteArray("{\"font_family\": 4}") << "font_family";
        QTest::newRow("font family control") << QByteArray("{\"font_family\": \"a\\u001bb\"}") << "font_family";
        QTest::newRow("radius") << QByteArray("{\"radius\": 400}") << "radius";
        QTest::newRow("border") << QByteArray("{\"border_width\": -1}") << "border_width";
        QTest::newRow("border auto") << QByteArray("{\"border_width\": \"auto\"}") << "border_width";
        QTest::newRow("list width") << QByteArray("{\"list_width\": 5}") << "list_width";
        QTest::newRow("history limit") << QByteArray("{\"history_limit\": 0}") << "history_limit";
        QTest::newRow("time format") << QByteArray("{\"time_format\": \"\"}") << "time_format";
        QTest::newRow("date format") << QByteArray("{\"date_format\": 7}") << "date_format";
        QTest::newRow("detail format") << QByteArray("{\"detail_format\": []}") << "detail_format";
        QTest::newRow("color name") << QByteArray("{\"color_accent\": \"Bright Red\"}") << "color_accent";
        QTest::newRow("color hex") << QByteArray("{\"color_error\": \"#12345\"}") << "color_error";
        QTest::newRow("color number") << QByteArray("{\"color_ok\": 255}") << "color_ok";
        QTest::newRow("key number") << QByteArray("{\"key_quit\": 3}") << "key_quit";
        QTest::newRow("key list of numbers") << QByteArray("{\"key_next\": [1]}") << "key_next";
        QTest::newRow("key empty text") << QByteArray("{\"key_help\": [\"\"]}") << "key_help";
        QTest::newRow("key control") << QByteArray("{\"key_help\": [\"a\\nb\"]}") << "key_help";
        QTest::newRow("too many keys")
            << QByteArray("{\"key_help\": [\"1\",\"2\",\"3\",\"4\",\"5\",\"6\",\"7\",\"8\",\"9\"]}") << "key_help";
    }

    void badWindowValuesAreErrorsNamingTheKey() {
        QFETCH(QByteArray, json);
        QFETCH(QString, key);
        const Result<WindowConfig> loaded = loadWindowText(json);
        QVERIFY(!loaded.ok());
        QCOMPARE(loaded.error().code, ErrorCode::Usage);
        QVERIFY2(loaded.error().message.startsWith("window.json: " + key + " must be "),
                 qPrintable(loaded.error().message));
        QVERIFY(loaded.error().message.endsWith('.'));
    }

    void unknownWindowKeysAreCollectedAndNotErrors() {
        QStringList unknown;
        const Result<WindowConfig> loaded =
            loadWindowText("{\"font_size\": 14, \"colour_accent\": \"#fff\", \"key_fly\": [\"F\"], \"theme\": 1}", &unknown);
        QVERIFY(loaded.ok());
        QCOMPARE(loaded.value().fontSize, 14);
        unknown.sort();
        QCOMPARE(unknown, (QStringList{"colour_accent", "key_fly", "theme"}));
    }

    void aWindowFileThatIsNotAnObjectIsAnError() {
        const Result<WindowConfig> loaded = loadWindowText("[]");
        QVERIFY(!loaded.ok());
        QCOMPARE(loaded.error().message, QString("window.json must be a JSON object."));
    }

    void colorValuesAreHexOrThemeNames() {
        for (const char *good : {"#fff", "#7aa2f7", "#7AA2F7", "accent", "dark_foreground", "bright_red", "color4"})
            QVERIFY2(WindowConfig::isColorValue(good), good);
        for (const char *bad : {"", "#", "#ffff", "#gggggg", "7aa2f7", "Accent", "_x", "rgb(1,2,3)", "red;", "a b",
                                "#7aa2f7ff"})
            QVERIFY2(!WindowConfig::isColorValue(bad), bad);
    }

    void everyCommandHasAKeyAndADescriptionAndAUniqueName() {
        QStringList names;
        for (const WindowCommand &command : WindowConfig::commands()) {
            QVERIFY2(!command.defaultKeys.isEmpty(), qPrintable(command.name));
            QVERIFY2(!command.description.isEmpty(), qPrintable(command.name));
            QVERIFY2(!names.contains(command.name), qPrintable(command.name));
            names << command.name;
        }
        QVERIFY(names.contains("quit"));
        QVERIFY(names.contains("help"));
        QCOMPARE(WindowConfig::colorRoles().size(), 11);
    }

    void noTwoCommandsShareADefaultKey() {
        QHash<QString, QString> owner;
        for (const WindowCommand &command : WindowConfig::commands()) {
            for (const QString &key : command.defaultKeys) {
                QVERIFY2(!owner.contains(key.toLower()),
                         qPrintable(key + " is the key of " + owner.value(key.toLower()) + " and " + command.name));
                owner.insert(key.toLower(), command.name);
            }
        }
    }

    // ---- The user's own catalogs ----

    void userCatalogsWinOverTheBuiltInOnes() {
        QTemporaryDir builtIn;
        QTemporaryDir own;
        writeFile(builtIn.filePath("en.json"), "{\"%n files\": {\"one\": \"%n file\", \"other\": \"%n files\"}}");
        writeFile(builtIn.filePath("ru.json"), "{\"Cancel\": \"Отменить\", \"Open\": \"Открыть\"}");
        writeFile(own.filePath("ru.json"), "{\"Cancel\": \"Стоп\", \"Retry\": \"Ещё раз\", \"Open\": \"\"}");

        const Localizer plain("ru", builtIn.path());
        QCOMPARE(plain.t("Cancel"), QString("Отменить"));
        QCOMPARE(plain.t("Retry"), QString("Retry"));

        const Localizer withOwn("ru", builtIn.path(), own.path());
        QCOMPARE(withOwn.t("Cancel"), QString("Стоп"));
        QCOMPARE(withOwn.t("Retry"), QString("Ещё раз"));
        // An empty string is no translation: the built-in one stays.
        QCOMPARE(withOwn.t("Open"), QString("Открыть"));
        // A counted string is not a notification text.
        QCOMPARE(withOwn.t("%n files"), QString("%n files"));

        const QHash<QString, QJsonValue> catalogs = readCatalogs("ru", {builtIn.path(), own.path()});
        QVERIFY(catalogs.value("%n files").isObject());
        QCOMPARE(catalogs.value("Cancel").toString(), QString("Стоп"));
    }

    void aUserCatalogAddsALanguageAndRewordsEnglish() {
        QTemporaryDir builtIn;
        QTemporaryDir own;
        writeFile(builtIn.filePath("ru.json"), "{\"Cancel\": \"Отменить\"}");
        writeFile(own.filePath("de.json"), "{\"Cancel\": \"Abbrechen\"}");
        writeFile(own.filePath("en.json"), "{\"Working…\": \"Thinking…\"}");

        const Localizer german("de", builtIn.path(), own.path());
        QCOMPARE(german.t("Cancel"), QString("Abbrechen"));
        // The user's English wording is the base of every language.
        QCOMPARE(german.t("Working…"), QString("Thinking…"));
        const Localizer english("en", builtIn.path(), own.path());
        QCOMPARE(english.t("Working…"), QString("Thinking…"));
        QCOMPARE(english.t("Cancel"), QString("Cancel"));
    }

    void aBrokenOrHugeUserCatalogChangesNothing() {
        QTemporaryDir builtIn;
        QTemporaryDir own;
        writeFile(builtIn.filePath("ru.json"), "{\"Cancel\": \"Отменить\"}");
        writeFile(own.filePath("ru.json"), "{\"Cancel\": ");
        QCOMPARE(Localizer("ru", builtIn.path(), own.path()).t("Cancel"), QString("Отменить"));

        QByteArray huge = "{\"Cancel\": \"" + QByteArray(1024 * 1024, 'x') + "\"}";
        writeFile(own.filePath("ru.json"), huge);
        QCOMPARE(Localizer("ru", builtIn.path(), own.path()).t("Cancel"), QString("Отменить"));
    }

    void aCatalogMayCarryCommentsLikeTheSettingsFiles() {
        QTemporaryDir builtIn;
        QTemporaryDir own;
        writeFile(own.filePath("ru.json"),
                  "\xEF\xBB\xBF{\n  // my own word for it\n  \"Cancel\": \"Стоп\", /* and */\n  \"Retry\": \"Ещё раз\",\n}\n");
        const Localizer localizer("ru", builtIn.path(), own.path());
        QCOMPARE(localizer.t("Cancel"), QString("Стоп"));
        QCOMPARE(localizer.t("Retry"), QString("Ещё раз"));
        QVERIFY(userCatalogProblems(own.path()).isEmpty());
    }

    void aCatalogThatIsAPipeOrADeviceIsSkippedAtOnce() {
        // Every hotkey run reads the catalogs. A pipe that nobody writes to
        // would hold that run for ever if it were opened.
        QTemporaryDir builtIn;
        QTemporaryDir own;
        writeFile(builtIn.filePath("ru.json"), "{\"Cancel\": \"Отменить\"}");
        QCOMPARE(::mkfifo(QFile::encodeName(own.filePath("ru.json")).constData(), 0600), 0);
        QVERIFY(QFile::link("/dev/zero", own.filePath("en.json")));
        QElapsedTimer timer;
        timer.start();
        QCOMPARE(Localizer("ru", builtIn.path(), own.path()).t("Cancel"), QString("Отменить"));
        QVERIFY(timer.elapsed() < 1000);
        const QStringList problems = userCatalogProblems(own.path());
        QCOMPARE(problems, (QStringList{"i18n/en.json is not an ordinary file.", "i18n/ru.json is not an ordinary file."}));
    }

    void everyCatalogThatWouldBeIgnoredIsNamedWithItsReason() {
        QTemporaryDir own;
        QVERIFY(userCatalogProblems(own.filePath("no-such-folder")).isEmpty());
        writeFile(own.filePath("de.json"), "{\"Cancel\": \"Abbrechen\"}");
        QVERIFY(userCatalogProblems(own.path()).isEmpty());

        writeFile(own.filePath("ru.json"), "{\n  \"Cancel\": \"Стоп\"\n  \"Retry\": \"Ещё\"\n}");
        writeFile(own.filePath("pt-BR.json"), "[]");
        writeFile(own.filePath("notes.json"), "{}");
        writeFile(own.filePath("uk.json"), "{\"a\": \"" + QByteArray(1024 * 1024, 'x') + "\"}");
        writeFile(own.filePath("readme.txt"), "not a catalog and not looked at");
        const QStringList problems = userCatalogProblems(own.path());
        QCOMPARE(problems.size(), 4);
        // A name that would never be opened is not a catalog that is fine:
        // catalogs are read as <language>.json exactly as Omarchy writes it.
        QTemporaryDir odd;
        writeFile(odd.filePath("ru.JSON"), "{\"Cancel\": \"Стоп\"}");
        writeFile(odd.filePath("pt-br.json"), "{\"Cancel\": \"Parar\"}");
        writeFile(odd.filePath("RU.json"), "{}");
        const QStringList oddOnes = userCatalogProblems(odd.path());
        QCOMPARE(oddOnes.size(), 3);
        for (const QString &problem : oddOnes)
            QVERIFY2(problem.contains("is not named after a language"), qPrintable(problem));
        QCOMPARE(Localizer("ru", odd.filePath("none"), odd.path()).t("Cancel"), QString("Cancel"));
        QCOMPARE(problems.at(0),
                 QString("i18n/notes.json is not named after a language, such as ru.json or pt-BR.json, and is never read."));
        QCOMPARE(problems.at(1), QString("i18n/pt-BR.json must be a JSON object."));
        QVERIFY2(problems.at(2).startsWith("i18n/ru.json is not valid JSON: ") && problems.at(2).endsWith(" at line 3."),
                 qPrintable(problems.at(2)));
        QCOMPARE(problems.at(3), QString("i18n/uk.json is larger than one megabyte."));
        // None of them quotes what the file holds.
        for (const QString &problem : problems)
            QVERIFY(!problem.contains("Стоп"));
    }

    void theReaderAndTheCheckAgreeOnWhichNamesAreRead() {
        // A language written "pt-br" by hand reads pt-BR.json like any other,
        // so the name the check asks for is the name that is read.
        QTemporaryDir builtIn;
        QTemporaryDir own;
        writeFile(own.filePath("pt-BR.json"), "{\"Cancel\": \"Parar\"}");
        writeFile(own.filePath("pt.json"), "{\"Retry\": \"De novo\"}");
        QVERIFY(userCatalogProblems(own.path()).isEmpty());
        for (const char *language : {"pt-BR", "pt-br", "pt-Br"}) {
            const Localizer localizer(language, builtIn.path(), own.path());
            QCOMPARE(localizer.t("Cancel"), QString("Parar"));
            QCOMPARE(localizer.t("Retry"), QString("De novo"));
        }
        // And what the check calls unreadable is not read under any spelling.
        QTemporaryDir odd;
        writeFile(odd.filePath("pt-br.json"), "{\"Cancel\": \"Parar\"}");
        QCOMPARE(userCatalogProblems(odd.path()).size(), 1);
        for (const char *language : {"pt-BR", "pt-br"})
            QCOMPARE(Localizer(language, builtIn.path(), odd.path()).t("Cancel"), QString("Cancel"));

        // A folder named like a catalog is said too.
        QVERIFY(QDir().mkpath(own.filePath("ru.json")));
        QCOMPARE(userCatalogProblems(own.path()), QStringList{"i18n/ru.json is not an ordinary file."});
    }

    void aLanguageCodeNeverBecomesAPath() {
        QTemporaryDir builtIn;
        QTemporaryDir own;
        writeFile(own.filePath("secret.json"), "{\"Cancel\": \"leaked\"}");
        writeFile(builtIn.filePath("x.json"), "{}");
        const QString traversal = "../" + QFileInfo(own.path()).fileName() + "/secret";
        QCOMPARE(Localizer(traversal, builtIn.path(), own.path()).t("Cancel"), QString("Cancel"));
    }
};

QTEST_GUILESS_MAIN(SettingsTests)
#include "settings_tests.moc"
