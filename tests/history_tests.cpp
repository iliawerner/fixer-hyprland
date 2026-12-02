#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtTest>

#include <sys/stat.h>

#include "fakes.h"
#include "history.h"

using namespace fixer;
using namespace fixer::test;

namespace {

// The permission bits of a path, as `ls -l` would show them.
int modeOf(const QString &path) {
    struct stat info {};
    if (::stat(QFile::encodeName(path).constData(), &info) != 0)
        return -1;
    return int(info.st_mode & 07777);
}

QJsonObject readJsonFile(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return QJsonDocument::fromJson(file.readAll()).object();
}

void writeRawFile(const QString &path, const QByteArray &content) {
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(content), content.size());
}

// Every field set, so a round trip proves each one is written and read back.
HistoryEntry fullEntry() {
    HistoryEntry entry;
    entry.id = "3f6c2c1e-8a41-4c0e-9d0b-5a1f0e7c2b90";
    entry.createdAt = QDateTime(QDate(2026, 11, 30), QTime(14, 3, 55, 123), QTimeZone::UTC);
    entry.updatedAt = QDateTime(QDate(2026, 11, 30), QTime(14, 3, 57, 480), QTimeZone::UTC);
    entry.action.file = "fix-grammar";
    entry.action.id = "7B0E6C1A-3F52-4D8E-9A41-5C2D8E0F1B36";
    entry.action.name = "Fix grammar";
    entry.action.promptTemplate = "Fix grammar: {text}. Return only the corrected text.";
    entry.action.modelName = "models/gemini-3.6-flash";
    entry.action.outputMode = OutputMode::Append;
    entry.windowClass = "chromium";
    entry.windowTitle = "A private title";
    entry.sourceText = "teh text";
    entry.prompt = "Fix grammar: teh text. Return only the corrected text.";
    entry.result = "teh text\nthe text";
    entry.errorMessage = "Something failed.";
    entry.status = EntryStatus::Succeeded;
    entry.stage = EntryStage::Delivery;
    entry.delivery = DeliveryOutcome::PasteSent;
    entry.retryOf = "11111111-2222-4333-8444-555555555555";
    entry.pid = 12345;
    return entry;
}

// Only what is required, and an empty selection.
HistoryEntry minimalEntry() {
    HistoryEntry entry;
    entry.id = "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee";
    entry.createdAt = QDateTime(QDate(2026, 11, 30), QTime(9, 0), QTimeZone::UTC);
    entry.updatedAt = entry.createdAt;
    entry.action.name = "Translate";
    entry.action.promptTemplate = "Translate: {text}";
    entry.action.modelName = "models/gemini-3.6-flash";
    entry.status = EntryStatus::Running;
    entry.stage = EntryStage::Capture;
    return entry;
}

void compareEntries(const HistoryEntry &actual, const HistoryEntry &expected) {
    QCOMPARE(actual.id, expected.id);
    QCOMPARE(actual.createdAt, expected.createdAt);
    QCOMPARE(actual.updatedAt, expected.updatedAt);
    QCOMPARE(actual.action.file, expected.action.file);
    QCOMPARE(actual.action.id, expected.action.id);
    QCOMPARE(actual.action.name, expected.action.name);
    QCOMPARE(actual.action.promptTemplate, expected.action.promptTemplate);
    QCOMPARE(actual.action.modelName, expected.action.modelName);
    QVERIFY(actual.action.outputMode == expected.action.outputMode);
    QCOMPARE(actual.windowClass, expected.windowClass);
    QCOMPARE(actual.windowTitle, expected.windowTitle);
    QCOMPARE(actual.sourceText, expected.sourceText);
    QCOMPARE(actual.prompt, expected.prompt);
    QCOMPARE(actual.result, expected.result);
    QCOMPARE(actual.errorMessage, expected.errorMessage);
    QVERIFY(actual.status == expected.status);
    QVERIFY(actual.stage == expected.stage);
    QVERIFY(actual.delivery == expected.delivery);
    QCOMPARE(actual.retryOf, expected.retryOf);
    QCOMPARE(actual.pid, expected.pid);
}

// Sets `value` at a dotted path such as "action.name"; an undefined value
// removes the key.
QJsonObject withKey(QJsonObject object, const QString &path, const QJsonValue &value) {
    const QStringList parts = path.split('.');
    if (parts.size() == 2) {
        QJsonObject inner = object.value(parts[0]).toObject();
        if (value.isUndefined())
            inner.remove(parts[1]);
        else
            inner.insert(parts[1], value);
        object.insert(parts[0], inner);
    } else if (value.isUndefined()) {
        object.remove(path);
    } else {
        object.insert(path, value);
    }
    return object;
}

// A store on a temporary folder with a clock that moves only when told.
struct Fixture {
    TempHome home;
    FakeClock clock;
    HistoryStore store{home.paths.historyDir, clock};

    // A new entry saved with the given status; the clock moves one second
    // afterwards so the next entry is newer.
    HistoryEntry saved(EntryStatus status, const QString &id = {}) {
        HistoryEntry entry = store.begin();
        if (!id.isEmpty())
            entry.id = id;
        entry.action.name = "Fix grammar";
        entry.action.promptTemplate = "Fix: {text}";
        entry.action.modelName = "models/gemini-3.6-flash";
        entry.status = status;
        const VoidResult result = store.save(entry);
        if (!result.ok())
            qWarning("save failed: %s", qPrintable(result.error().message));
        clock.advance(1000);
        return entry;
    }

    QStringList fileNames() const {
        return QDir(home.paths.historyDir).entryList({"*.json"}, QDir::Files, QDir::Name);
    }
};

} // namespace

class HistoryTests : public QObject {
    Q_OBJECT

private slots:
    void fullEntryRoundTripsThroughJson() {
        const HistoryEntry entry = fullEntry();
        // Through the text as well, as it goes through a file.
        const QByteArray text = QJsonDocument(entry.toJson()).toJson();
        const Result<HistoryEntry> read = HistoryEntry::fromJson(QJsonDocument::fromJson(text).object());
        QVERIFY(read.ok());
        compareEntries(read.value(), entry);
    }

    void minimalEntryLeavesOptionalKeysOutButWritesSourceText() {
        const HistoryEntry entry = minimalEntry();
        const QJsonObject json = entry.toJson();
        for (const char *key : {"source", "prompt", "result", "errorMessage", "delivery", "retryOf"})
            QVERIFY2(!json.contains(QLatin1String(key)), key);
        QVERIFY(!json.value("action").toObject().contains("id"));
        QVERIFY(json.contains("sourceText"));
        QCOMPARE(json.value("sourceText").toString(), QString());

        const Result<HistoryEntry> read = HistoryEntry::fromJson(json);
        QVERIFY(read.ok());
        compareEntries(read.value(), entry);
    }

    void sourceIsWrittenWhenOnlyTheClassIsKnown() {
        HistoryEntry entry = minimalEntry();
        entry.windowClass = "kitty";
        const QJsonObject source = entry.toJson().value("source").toObject();
        QCOMPARE(source.value("windowClass").toString(), QString("kitty"));
        QVERIFY(!source.contains("windowTitle"));
    }

    void missingRequiredKeyIsHistoryRead_data() {
        QTest::addColumn<QString>("key");
        for (const char *key : {"id", "createdAt", "updatedAt", "action", "action.name", "action.promptTemplate",
                                "action.modelName", "action.outputMode", "status", "stage"})
            QTest::newRow(key) << QString(key);
    }

    void missingRequiredKeyIsHistoryRead() {
        QFETCH(QString, key);
        const QJsonObject json = withKey(fullEntry().toJson(), key, QJsonValue(QJsonValue::Undefined));
        const Result<HistoryEntry> read = HistoryEntry::fromJson(json);
        QVERIFY(!read.ok());
        QVERIFY(read.error().code == ErrorCode::HistoryRead);
        QCOMPARE(read.error().message, QString("The history entry could not be read."));
        QVERIFY2(read.error().detail.contains(key), qPrintable(read.error().detail));
    }

    void wrongTypeOrUnknownNameIsHistoryRead_data() {
        QTest::addColumn<QString>("key");
        QTest::addColumn<QJsonValue>("value");
        QTest::newRow("id is a number") << "id" << QJsonValue(5);
        QTest::newRow("id is empty") << "id" << QJsonValue("");
        QTest::newRow("createdAt is a number") << "createdAt" << QJsonValue(5);
        QTest::newRow("createdAt is not a date") << "createdAt" << QJsonValue("yesterday");
        QTest::newRow("updatedAt is not a date") << "updatedAt" << QJsonValue("2026-13-45");
        QTest::newRow("action is a string") << "action" << QJsonValue("Fix grammar");
        QTest::newRow("action.name is a number") << "action.name" << QJsonValue(1);
        QTest::newRow("unknown outputMode") << "action.outputMode" << QJsonValue("Sideways");
        QTest::newRow("unknown status") << "status" << QJsonValue("done");
        QTest::newRow("unknown stage") << "stage" << QJsonValue("thinking");
        QTest::newRow("unknown delivery") << "delivery" << QJsonValue("teleported");
        QTest::newRow("result is a number") << "result" << QJsonValue(7);
        QTest::newRow("source is an array") << "source" << QJsonValue(QJsonArray{"chromium"});
        QTest::newRow("pid is a string") << "pid" << QJsonValue("12345");
    }

    void wrongTypeOrUnknownNameIsHistoryRead() {
        QFETCH(QString, key);
        QFETCH(QJsonValue, value);
        const Result<HistoryEntry> read = HistoryEntry::fromJson(withKey(fullEntry().toJson(), key, value));
        QVERIFY(!read.ok());
        QVERIFY(read.error().code == ErrorCode::HistoryRead);
        QCOMPARE(read.error().message, QString("The history entry could not be read."));
    }

    void unknownExtraKeysAreIgnored() {
        QJsonObject json = fullEntry().toJson();
        json.insert("addedLater", QJsonObject{{"anything", true}});
        json = withKey(json, "action.color", "blue");
        const Result<HistoryEntry> read = HistoryEntry::fromJson(json);
        QVERIFY(read.ok());
        compareEntries(read.value(), fullEntry());
    }

    void lowerCaseOutputModeIsAccepted() {
        const QJsonObject json = withKey(fullEntry().toJson(), "action.outputMode", "replace");
        const Result<HistoryEntry> read = HistoryEntry::fromJson(json);
        QVERIFY(read.ok());
        QVERIFY(read.value().action.outputMode == OutputMode::Replace);
    }

    void beginStartsARunningEntryOfThisProcess() {
        Fixture f;
        const HistoryEntry entry = f.store.begin();
        QVERIFY(QRegularExpression("^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$")
                    .match(entry.id)
                    .hasMatch());
        QCOMPARE(entry.createdAt, f.clock.now());
        QCOMPARE(entry.updatedAt, f.clock.now());
        QCOMPARE(entry.pid, QCoreApplication::applicationPid());
        QVERIFY(entry.status == EntryStatus::Running);
        QVERIFY(!entry.isFinished());
        QVERIFY(f.store.begin().id != entry.id);
        // Nothing is written until save().
        QVERIFY(!QDir(f.home.paths.historyDir).exists());
    }

    void savedFileUsesMacNamesAndValues() {
        Fixture f;
        HistoryEntry entry = f.store.begin();
        entry.action = fullEntry().action;
        entry.action.outputMode = OutputMode::Replace;
        entry.status = EntryStatus::Succeeded;
        entry.stage = EntryStage::Delivery;
        entry.delivery = DeliveryOutcome::PasteSent;
        QVERIFY(f.store.save(entry).ok());

        const QJsonObject json = readJsonFile(f.home.paths.historyDir + "/" + f.fileNames().value(0));
        QCOMPARE(json.value("action").toObject().value("outputMode").toString(), QString("Replace"));
        QCOMPARE(json.value("status").toString(), QString("succeeded"));
        QCOMPARE(json.value("stage").toString(), QString("delivery"));
        QCOMPARE(json.value("delivery").toString(), QString("pasteSent"));
        QCOMPARE(json.value("createdAt").toString(), QString("2026-11-30T12:00:00.000Z"));
        QCOMPARE(json.value("updatedAt").toString(), QString("2026-11-30T12:00:00.000Z"));
        QCOMPARE(json.value("id").toString(), entry.id);
        QCOMPARE(json.value("pid").toInteger(), QCoreApplication::applicationPid());
    }

    void savedFileAndFolderArePrivate() {
        Fixture f;
        f.saved(EntryStatus::Succeeded);
        QCOMPARE(modeOf(f.home.paths.historyDir), 0700);
        QCOMPARE(f.fileNames().size(), 1);
        QCOMPARE(modeOf(f.home.paths.historyDir + "/" + f.fileNames().first()), 0600);
    }

    void fileNameIsCreationTimeAndId() {
        Fixture f;
        f.clock.advance(4567);
        const HistoryEntry entry = f.saved(EntryStatus::Succeeded);
        QCOMPARE(f.fileNames(), QStringList{"20261130T120004567Z-" + entry.id + ".json"});
    }

    void listIsNewestFirstAndHonoursTheLimit() {
        Fixture f;
        const HistoryEntry first = f.saved(EntryStatus::Succeeded);
        const HistoryEntry second = f.saved(EntryStatus::Failed);
        const HistoryEntry third = f.saved(EntryStatus::Running);

        const QList<HistoryEntry> all = f.store.list();
        QCOMPARE(all.size(), 3);
        QCOMPARE(all[0].id, third.id);
        QCOMPARE(all[1].id, second.id);
        QCOMPARE(all[2].id, first.id);

        const QList<HistoryEntry> two = f.store.list(2);
        QCOMPARE(two.size(), 2);
        QCOMPARE(two[0].id, third.id);
        QCOMPARE(f.store.latest()->id, third.id);
    }

    void emptyFolderListsNothing() {
        Fixture f;
        QVERIFY(f.store.list().isEmpty());
        QVERIFY(!f.store.latest());
        QVERIFY(!f.store.latestWithResult());
    }

    void latestWithResultSkipsEntriesWithoutResult() {
        Fixture f;
        HistoryEntry withResult = f.store.begin();
        withResult.action = fullEntry().action;
        withResult.status = EntryStatus::Succeeded;
        withResult.result = "the text";
        QVERIFY(f.store.save(withResult).ok());
        f.clock.advance(1000);
        f.saved(EntryStatus::Failed);

        QCOMPARE(f.store.latest()->result, QString());
        QCOMPARE(f.store.latestWithResult()->id, withResult.id);
    }

    void loadFindsAnEntryByIdAndByUniquePrefix() {
        Fixture f;
        const HistoryEntry wanted = f.saved(EntryStatus::Succeeded, "aaaa1111-0000-4000-8000-000000000000");
        f.saved(EntryStatus::Succeeded, "aaaa2222-0000-4000-8000-000000000000");
        f.saved(EntryStatus::Succeeded, "bbbb3333-0000-4000-8000-000000000000");

        const Result<HistoryEntry> byId = f.store.load(wanted.id);
        QVERIFY(byId.ok());
        compareEntries(byId.value(), wanted);

        const Result<HistoryEntry> byPrefix = f.store.load("aaaa1");
        QVERIFY(byPrefix.ok());
        QCOMPARE(byPrefix.value().id, wanted.id);

        const Result<HistoryEntry> upperCase = f.store.load("AAAA1");
        QVERIFY(upperCase.ok());
        QCOMPARE(upperCase.value().id, wanted.id);
    }

    void loadReportsAnAmbiguousPrefix() {
        Fixture f;
        f.saved(EntryStatus::Succeeded, "aaaa1111-0000-4000-8000-000000000000");
        f.saved(EntryStatus::Succeeded, "aaaa2222-0000-4000-8000-000000000000");

        const Result<HistoryEntry> read = f.store.load("aaaa");
        QVERIFY(!read.ok());
        QVERIFY(read.error().code == ErrorCode::HistoryRead);
        QCOMPARE(read.error().message, QString("Several history entries start with aaaa."));
    }

    void loadReportsAnUnknownId() {
        Fixture f;
        f.saved(EntryStatus::Succeeded, "aaaa1111-0000-4000-8000-000000000000");

        const Result<HistoryEntry> read = f.store.load("cccc");
        QVERIFY(!read.ok());
        QVERIFY(read.error().code == ErrorCode::HistoryRead);
        QCOMPARE(read.error().message, QString("There is no history entry cccc."));

        const Result<HistoryEntry> empty = f.store.load(QString());
        QVERIFY(!empty.ok());
        QVERIFY(empty.error().code == ErrorCode::HistoryRead);
    }

    void savingTwiceKeepsOneFileAndMovesUpdatedAt() {
        Fixture f;
        HistoryEntry entry = f.saved(EntryStatus::Running);
        const QDateTime firstUpdate = entry.updatedAt;
        f.clock.advance(2500);
        entry.status = EntryStatus::Succeeded;
        QVERIFY(f.store.save(entry).ok());

        QCOMPARE(f.fileNames().size(), 1);
        QCOMPARE(entry.updatedAt, firstUpdate.addMSecs(3500));
        const Result<HistoryEntry> read = f.store.load(entry.id);
        QVERIFY(read.ok());
        QCOMPARE(read.value().updatedAt, entry.updatedAt);
        QCOMPARE(read.value().createdAt, entry.createdAt);
        QVERIFY(read.value().status == EntryStatus::Succeeded);
    }

    void saveIntoAFolderThatCannotBeMadeIsHistoryWrite() {
        QTemporaryDir dir;
        writeRawFile(dir.path() + "/blocker", "not a folder");
        FakeClock clock;
        HistoryStore store(dir.path() + "/blocker/history", clock);
        HistoryEntry entry = store.begin();
        entry.action = fullEntry().action;
        const QDateTime before = entry.updatedAt;
        clock.advance(1000);

        const VoidResult result = store.save(entry);
        QVERIFY(!result.ok());
        QVERIFY(result.error().code == ErrorCode::HistoryWrite);
        QCOMPARE(result.error().message, QString("The history entry could not be written."));
        QCOMPARE(entry.updatedAt, before);
    }

    void saveRefusesAnIdThatLeavesTheFolder() {
        Fixture f;
        HistoryEntry entry = f.store.begin();
        entry.id = "../escape";
        const VoidResult result = f.store.save(entry);
        QVERIFY(!result.ok());
        QVERIFY(result.error().code == ErrorCode::HistoryWrite);
        QVERIFY(!QFile::exists(f.home.paths.stateDir + "/escape.json"));
    }

    void purgeExpiredDeletesOnlyOldFinishedEntries() {
        Fixture f;
        const HistoryEntry oldFinished = f.saved(EntryStatus::Succeeded);
        const HistoryEntry oldFailed = f.saved(EntryStatus::Failed);
        const HistoryEntry oldRunning = f.saved(EntryStatus::Running);
        f.clock.jumpDays(10);
        const HistoryEntry recent = f.saved(EntryStatus::Succeeded);

        QCOMPARE(f.store.purgeExpired(7), 2);
        QVERIFY(!f.store.load(oldFinished.id).ok());
        QVERIFY(!f.store.load(oldFailed.id).ok());
        QVERIFY(f.store.load(oldRunning.id).ok());
        QVERIFY(f.store.load(recent.id).ok());

        // Ten days is not more than a limit of eleven.
        QCOMPARE(f.store.purgeExpired(11), 0);
    }

    void purgeExpiredWithZeroDaysKeepsEverything() {
        Fixture f;
        f.saved(EntryStatus::Succeeded);
        f.clock.jumpDays(4000);
        QCOMPARE(f.store.purgeExpired(0), 0);
        QCOMPARE(f.store.purgeExpired(-3), 0);
        QCOMPARE(f.store.list().size(), 1);
    }

    void markInterruptedSparesTheLiveRunAndFinishedEntries() {
        Fixture f;
        const HistoryEntry live = f.saved(EntryStatus::Running);
        const HistoryEntry dead = f.saved(EntryStatus::Running);
        const HistoryEntry finished = f.saved(EntryStatus::Succeeded);

        QCOMPARE(f.store.markInterrupted(live.id), 1);
        QVERIFY(f.store.load(live.id).value().status == EntryStatus::Running);
        const HistoryEntry marked = f.store.load(dead.id).value();
        QVERIFY(marked.status == EntryStatus::Interrupted);
        QCOMPARE(marked.updatedAt, f.clock.now());
        const HistoryEntry untouched = f.store.load(finished.id).value();
        QVERIFY(untouched.status == EntryStatus::Succeeded);
        QCOMPARE(untouched.updatedAt, finished.updatedAt);
        QCOMPARE(f.fileNames().size(), 3);

        // With no live run, the remaining running entry is marked as well.
        QCOMPARE(f.store.markInterrupted(QString()), 1);
        QVERIFY(f.store.load(live.id).value().status == EntryStatus::Interrupted);
        QCOMPARE(f.store.markInterrupted(QString()), 0);
    }

    void clearFinishedDeletesEveryFinishedEntry() {
        Fixture f;
        const HistoryEntry running = f.saved(EntryStatus::Running);
        f.saved(EntryStatus::Succeeded);
        f.saved(EntryStatus::Failed);
        f.saved(EntryStatus::Cancelled);
        f.saved(EntryStatus::Interrupted);

        const Result<int> cleared = f.store.clearFinished();
        QVERIFY(cleared.ok());
        QCOMPARE(cleared.value(), 4);
        const QList<HistoryEntry> left = f.store.list();
        QCOMPARE(left.size(), 1);
        QCOMPARE(left.first().id, running.id);
    }

    void damagedFileIsSkippedByListAndReportedByLoad() {
        Fixture f;
        const HistoryEntry good = f.saved(EntryStatus::Succeeded);
        const QString damagedId = "dead0000-0000-4000-8000-000000000000";
        writeRawFile(f.home.paths.historyDir + "/20261130T130000000Z-" + damagedId + ".json", "{not json");
        const QString incompleteId = "dead1111-0000-4000-8000-000000000000";
        writeRawFile(f.home.paths.historyDir + "/20261130T140000000Z-" + incompleteId + ".json",
                     R"({"id": "dead1111-0000-4000-8000-000000000000", "status": "succeeded"})");
        writeRawFile(f.home.paths.historyDir + "/notes.json", "{}");

        const QList<HistoryEntry> all = f.store.list();
        QCOMPARE(all.size(), 1);
        QCOMPARE(all.first().id, good.id);
        QCOMPARE(f.store.list(1).size(), 1);
        QCOMPARE(f.store.latest()->id, good.id);

        const Result<HistoryEntry> damaged = f.store.load(damagedId);
        QVERIFY(!damaged.ok());
        QVERIFY(damaged.error().code == ErrorCode::HistoryRead);
        QCOMPARE(damaged.error().message, "The history entry " + damagedId + " could not be read.");

        const Result<HistoryEntry> incomplete = f.store.load("dead1");
        QVERIFY(!incomplete.ok());
        QVERIFY(incomplete.error().code == ErrorCode::HistoryRead);

        // Housekeeping leaves files it cannot read alone.
        f.clock.jumpDays(100);
        QCOMPARE(f.store.purgeExpired(1), 1);
        QVERIFY(f.store.clearFinished().ok());
        QCOMPARE(f.fileNames().size(), 3);
    }

    void removeDeletesOneEntry() {
        Fixture f;
        const HistoryEntry kept = f.saved(EntryStatus::Succeeded);
        const HistoryEntry removed = f.saved(EntryStatus::Succeeded);
        QVERIFY(f.store.remove(removed.id).ok());
        QCOMPARE(f.store.list().size(), 1);
        QCOMPARE(f.store.list().first().id, kept.id);

        const VoidResult missing = f.store.remove(removed.id);
        QVERIFY(!missing.ok());
        QVERIFY(missing.error().code == ErrorCode::HistoryRead);
    }
};

QTEST_GUILESS_MAIN(HistoryTests)
#include "history_tests.moc"
