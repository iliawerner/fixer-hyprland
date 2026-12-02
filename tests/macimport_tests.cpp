#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QUuid>
#include <QtTest>

#include "actions.h"
#include "fakes.h"
#include "macimport.h"
#include "result.h"
#include "types.h"

using namespace fixer;
using fixer::test::TempHome;

namespace {

const QString dictationId = "D1C7A710-0000-4000-8000-000000000001";
const QString grammarId = "7B0E6C1A-3F52-4D8E-9A41-5C2D8E0F1B36";
const QString otherId = "2A4C6E80-1B3D-4F5A-8C7E-9D0B1A2C3E4F";

QByteArray jsonOf(const QJsonArray &array) {
    return QJsonDocument(array).toJson(QJsonDocument::Compact);
}

QJsonObject macAction(const QString &id, const QString &name, const QString &prompt) {
    return QJsonObject{{"id", id},
                       {"kind", "text"},
                       {"name", name},
                       {"shortcutName", "SHORTCUT"},
                       {"promptTemplate", prompt},
                       {"modelName", "models/gemini-3.6-flash"},
                       {"outputMode", "Replace"},
                       {"isEnabled", true},
                       {"voiceActivationMode", "toggle"}};
}

QStringList actionFiles(const QString &directory) {
    return QDir(directory).entryList({"*.txt"}, QDir::Files, QDir::Name);
}

bool writeRaw(const QString &path, const QByteArray &content) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(content) == content.size();
}

QByteArray readRaw(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

bool isUpperUuid(const QString &text) {
    return !QUuid::fromString(text).isNull() && text == text.toUpper() && text.size() == 36;
}

} // namespace

class MacImportTests : public QObject {
    Q_OBJECT

private slots:
    void importWritesTextActionsAndSkipsDictation() {
        TempHome home;
        const ActionStore store(home.paths.actionsDir);
        QJsonObject grammar = macAction(grammarId, "Fix grammar", "Fix: {text}");
        grammar.insert("outputMode", "Append");
        grammar.insert("modelName", "models/gemini-3.6-pro");
        QJsonObject dictationByKind = macAction(otherId, "Dictation", "{voice}");
        dictationByKind.insert("kind", "dictation");
        const QJsonObject dictationById = macAction(dictationId.toLower(), "Dictate", "Clean up: {text}");

        const Result<ImportReport> report =
            importMacActions(jsonOf({grammar, dictationByKind, dictationById}), store, false);
        QVERIFY(report.ok());
        QCOMPARE(report.value().created, QStringList({"Fix grammar (fix-grammar)"}));
        QCOMPARE(report.value().skippedDictation, QStringList({"Dictation", "Dictate"}));
        QVERIFY(report.value().problems.isEmpty());
        QCOMPARE(actionFiles(home.paths.actionsDir), QStringList({"fix-grammar.txt"}));

        const Action action = store.load("fix-grammar").value();
        QCOMPARE(action.name, QString("Fix grammar"));
        QCOMPARE(action.id, grammarId);
        QCOMPARE(action.model, QString("models/gemini-3.6-pro"));
        QCOMPARE(action.output, OutputMode::Append);
        QVERIFY(action.enabled);
        QCOMPARE(action.prompt, QString("Fix: {text}"));
    }

    void importWritesIdAsTheMacGaveIt() {
        TempHome home;
        const ActionStore store(home.paths.actionsDir);
        QVERIFY(importMacActions(jsonOf({macAction(grammarId.toLower(), "Fix", "{text}")}), store, false).ok());
        QCOMPARE(store.load("fix").value().id, grammarId.toLower());
    }

    void importSwitchesOffVoiceActions() {
        TempHome home;
        const ActionStore store(home.paths.actionsDir);
        const Result<ImportReport> report =
            importMacActions(jsonOf({macAction(grammarId, "Voice note", "Clean up {voice} about {text}")}), store, false);
        QVERIFY(report.ok());
        QCOMPARE(report.value().created, QStringList({"Voice note (voice-note)"}));
        QCOMPARE(report.value().disabledVoice, QStringList({"Voice note (voice-note)"}));
        QVERIFY(!store.load("voice-note").value().enabled);
    }

    void importListsActionsWithoutText() {
        TempHome home;
        const ActionStore store(home.paths.actionsDir);
        const Result<ImportReport> report =
            importMacActions(jsonOf({macAction(grammarId, "Joke", "Tell me a joke.")}), store, false);
        QVERIFY(report.ok());
        QCOMPARE(report.value().withoutText, QStringList({"Joke (joke)"}));
        QCOMPARE(report.value().created, QStringList({"Joke (joke)"}));
        QCOMPARE(store.load("joke").value().prompt, QString("Tell me a joke."));
        QVERIFY(store.load("joke").value().enabled);
    }

    void importTakesMacDefaultsForMissingOrMistypedKeys() {
        TempHome home;
        const ActionStore store(home.paths.actionsDir);
        const QJsonObject mistyped{{"name", 5}, {"outputMode", 2}, {"isEnabled", "no"}, {"promptTemplate", true}};
        const Result<ImportReport> report = importMacActions(jsonOf({QJsonObject(), mistyped}), store, false);
        QVERIFY(report.ok());
        QCOMPARE(report.value().created, QStringList({"New action (new-action)", "New action (new-action-2)"}));
        for (const QString &file : {QString("new-action"), QString("new-action-2")}) {
            const Action action = store.load(file).value();
            QCOMPARE(action.name, QString("New action"));
            QCOMPARE(action.prompt, QString("Fix grammar and phrasing: {text}"));
            QCOMPARE(action.model, QString("models/gemini-3.6-flash"));
            QCOMPARE(action.output, OutputMode::Replace);
            QVERIFY(action.enabled);
            QVERIFY(action.id.isEmpty());
        }
    }

    void importKeepsTheDisabledFlag() {
        TempHome home;
        const ActionStore store(home.paths.actionsDir);
        QJsonObject off = macAction(grammarId, "Off", "{text}");
        off.insert("isEnabled", false);
        QVERIFY(importMacActions(jsonOf({off}), store, false).ok());
        QVERIFY(!store.load("off").value().enabled);
    }

    void secondImportLeavesActionsWithTheSameIdAlone() {
        TempHome home;
        const ActionStore store(home.paths.actionsDir);
        QVERIFY(importMacActions(jsonOf({macAction(grammarId, "Fix grammar", "First {text}")}), store, false).ok());
        const QByteArray before = readRaw(store.pathFor("fix-grammar"));

        const QJsonArray again{macAction(grammarId.toLower(), "Renamed", "Second {text}")};
        const Result<ImportReport> report = importMacActions(jsonOf(again), store, false);
        QVERIFY(report.ok());
        QCOMPARE(report.value().unchanged, QStringList({"Fix grammar (fix-grammar)"}));
        QVERIFY(report.value().created.isEmpty());
        QVERIFY(report.value().updated.isEmpty());
        QCOMPARE(readRaw(store.pathFor("fix-grammar")), before);
        QCOMPARE(actionFiles(home.paths.actionsDir), QStringList({"fix-grammar.txt"}));
    }

    void updateReplacesTheActionInTheSameFile() {
        TempHome home;
        const ActionStore store(home.paths.actionsDir);
        QVERIFY(importMacActions(jsonOf({macAction(grammarId, "Fix grammar", "First {text}")}), store, false).ok());

        const QJsonArray again{macAction(grammarId.toLower(), "Renamed", "Second {text}")};
        const Result<ImportReport> report = importMacActions(jsonOf(again), store, true);
        QVERIFY(report.ok());
        QCOMPARE(report.value().updated, QStringList({"Renamed (fix-grammar)"}));
        QVERIFY(report.value().created.isEmpty());
        QCOMPARE(actionFiles(home.paths.actionsDir), QStringList({"fix-grammar.txt"}));
        const Action action = store.load("fix-grammar").value();
        QCOMPARE(action.name, QString("Renamed"));
        QCOMPARE(action.prompt, QString("Second {text}"));
        QCOMPARE(action.id, grammarId.toLower());
    }

    void takenNameGetsANumber() {
        TempHome home;
        const ActionStore store(home.paths.actionsDir);
        QVERIFY(writeRaw(store.pathFor("summarize"), "Mine: {text}\n"));
        const QJsonArray entries{macAction(grammarId, "Summarize", "A {text}"),
                                 macAction(otherId, "Summarize", "B {text}")};
        const Result<ImportReport> report = importMacActions(jsonOf(entries), store, false);
        QVERIFY(report.ok());
        QCOMPARE(report.value().created, QStringList({"Summarize (summarize-2)", "Summarize (summarize-3)"}));
        QCOMPARE(store.load("summarize").value().prompt, QString("Mine: {text}"));
        QCOMPARE(store.load("summarize-2").value().prompt, QString("A {text}"));
        QCOMPARE(store.load("summarize-3").value().prompt, QString("B {text}"));
    }

    void nameWithoutLatinOrCyrillicUsesTheId() {
        TempHome home;
        const ActionStore store(home.paths.actionsDir);
        const QString japanese = QString::fromUtf8("\xE8\xA6\x81\xE7\xB4\x84");
        const QString russian = QString::fromUtf8("\xD0\x98\xD1\x81\xD0\xBF\xD1\x80\xD0\xB0\xD0\xB2\xD0\xB8\xD1\x82\xD1\x8C");
        const QJsonArray entries{macAction(grammarId, japanese, "{text}"), macAction(otherId, russian, "{text}")};
        const Result<ImportReport> report = importMacActions(jsonOf(entries), store, false);
        QVERIFY(report.ok());
        QCOMPARE(report.value().created,
                 QStringList({japanese + " (action-7b0e6c1a)", russian + " (ispravit)"}));
        QCOMPARE(store.load("action-7b0e6c1a").value().name, japanese);
    }

    void invalidModelIsLeftOutAndNoted() {
        TempHome home;
        const ActionStore store(home.paths.actionsDir);
        QJsonObject entry = macAction(grammarId, "Fix", "{text}");
        entry.insert("modelName", "gemini flash?");
        const Result<ImportReport> report = importMacActions(jsonOf({entry}), store, false);
        QVERIFY(report.ok());
        QCOMPARE(report.value().created, QStringList({"Fix (fix)"}));
        QCOMPARE(report.value().problems,
                 QStringList({"Fix (fix): the model \"gemini flash?\" is not a valid model id, so the action follows "
                              "the default model."}));
        QVERIFY(store.load("fix").value().model.isEmpty());
    }

    void unreadableEntriesAreReportedAndOthersImported() {
        TempHome home;
        const ActionStore store(home.paths.actionsDir);
        const QJsonArray entries{QJsonValue(7),
                                 macAction(grammarId, "Blank", "  \n "),
                                 macAction("bad\nid: x", "Broken id", "{text}"),
                                 macAction(otherId, "Good", "{text}"),
                                 macAction(otherId.toLower(), "Twin", "{text}")};
        const Result<ImportReport> report = importMacActions(jsonOf(entries), store, false);
        QVERIFY(report.ok());
        QCOMPARE(report.value().created, QStringList({"Good (good)"}));
        QCOMPARE(report.value().problems, QStringList({"Entry 1 is not a JSON object.",
                                                       "Entry 2 (Blank) has an empty prompt.",
                                                       "Entry 3 (Broken id) has an id that is not a UUID.",
                                                       "Entry 5 (Twin) repeats the id of an earlier entry."}));
        QCOMPARE(actionFiles(home.paths.actionsDir), QStringList({"good.txt"}));
    }

    void nameWithLineBreakStaysOnOneHeaderLine() {
        TempHome home;
        const ActionStore store(home.paths.actionsDir);
        QVERIFY(importMacActions(jsonOf({macAction(grammarId, "Two\nlines", "{text}")}), store, false).ok());
        const Result<Action> action = store.load("two-lines");
        QVERIFY(action.ok());
        QCOMPARE(action.value().name, QString("Two lines"));
        QVERIFY(action.value().extraHeader.isEmpty());
    }

    void inputThatIsNotAnArrayIsAnErrorAndWritesNothing_data() {
        QTest::addColumn<QByteArray>("json");
        QTest::newRow("object") << QByteArray(R"({"savedActions": []})");
        QTest::newRow("garbage") << QByteArray("[{\"name\": ");
        QTest::newRow("empty") << QByteArray();
        QTest::newRow("string") << QByteArray("\"text\"");
    }

    void inputThatIsNotAnArrayIsAnErrorAndWritesNothing() {
        QFETCH(QByteArray, json);
        TempHome home;
        const ActionStore store(home.paths.actionsDir);
        const Result<ImportReport> report = importMacActions(json, store, false);
        QVERIFY(!report.ok());
        QCOMPARE(report.error().code, ErrorCode::Usage);
        QCOMPARE(report.error().message, QString("The input is not a JSON array of Mac actions."));
        QVERIFY(!QFileInfo::exists(home.paths.actionsDir));
    }

    void exportWritesAllNineMacKeys() {
        Action replace;
        replace.file = "fix";
        replace.name = "Fix";
        replace.prompt = "Fix: {text}";
        replace.id = grammarId.toLower();
        replace.model = "models/gemini-3.6-pro";
        Action append = replace;
        append.file = "reply";
        append.name = "Reply";
        append.id.clear();
        append.model.clear();
        append.output = OutputMode::Append;
        append.enabled = false;

        const QByteArray json = exportMacActions({replace, append});
        QVERIFY(json.contains("\n    "));
        const QJsonArray array = QJsonDocument::fromJson(json).array();
        QCOMPARE(array.size(), 2);
        const QSet<QString> keys{"id", "kind", "name", "shortcutName", "promptTemplate",
                                 "modelName", "outputMode", "isEnabled", "voiceActivationMode"};
        for (const QJsonValue &value : array) {
            const QJsonObject object = value.toObject();
            const QStringList objectKeys = object.keys();
            QCOMPARE(QSet<QString>(objectKeys.begin(), objectKeys.end()), keys);
            QCOMPARE(object.value("kind").toString(), QString("text"));
            QCOMPARE(object.value("voiceActivationMode").toString(), QString("toggle"));
            QVERIFY(isUpperUuid(object.value("shortcutName").toString()));
            QVERIFY(isUpperUuid(object.value("id").toString()));
        }
        const QJsonObject first = array.at(0).toObject();
        QCOMPARE(first.value("id").toString(), grammarId);
        QCOMPARE(first.value("name").toString(), QString("Fix"));
        QCOMPARE(first.value("promptTemplate").toString(), QString("Fix: {text}"));
        QCOMPARE(first.value("modelName").toString(), QString("models/gemini-3.6-pro"));
        QCOMPARE(first.value("outputMode").toString(), QString("Replace"));
        QCOMPARE(first.value("isEnabled").toBool(), true);
        const QJsonObject second = array.at(1).toObject();
        QCOMPARE(second.value("modelName").toString(), QString("models/gemini-3.6-flash"));
        QCOMPARE(second.value("outputMode").toString(), QString("Append"));
        QCOMPARE(second.value("isEnabled").toBool(), false);
        QVERIFY(first.value("shortcutName") != second.value("shortcutName"));
    }

    void exportOfNothingIsAnEmptyArray() {
        const QJsonDocument document = QJsonDocument::fromJson(exportMacActions({}));
        QVERIFY(document.isArray());
        QVERIFY(document.array().isEmpty());
    }

    void importOfTheExportGivesTheSameActions() {
        Action fix;
        fix.file = "fix-grammar";
        fix.name = "Fix grammar";
        fix.prompt = "Fix: {text}\n\nKeep the tone.";
        fix.id = grammarId;
        fix.model = "models/gemini-3.6-flash";
        Action reply = fix;
        reply.file = "reply-draft";
        reply.name = "Reply draft";
        reply.prompt = "Reply to: {text}";
        reply.id = otherId;
        reply.model = "models/gemini-3.6-pro";
        reply.output = OutputMode::Append;
        reply.enabled = false;

        TempHome home;
        const ActionStore store(home.paths.actionsDir);
        const Result<ImportReport> report = importMacActions(exportMacActions({fix, reply}), store, false);
        QVERIFY(report.ok());
        QVERIFY(report.value().problems.isEmpty());
        const QList<Action> imported = store.list().actions;
        QCOMPARE(imported.size(), 2);
        const QList<Action> expected{fix, reply};
        for (qsizetype index = 0; index < expected.size(); ++index) {
            const Action &a = imported.at(index);
            const Action &b = expected.at(index);
            QCOMPARE(a.file, b.file);
            QCOMPARE(a.name, b.name);
            QCOMPARE(a.prompt, b.prompt);
            QCOMPARE(a.id, b.id);
            QCOMPARE(a.model, b.model);
            QCOMPARE(a.output, b.output);
            QCOMPARE(a.enabled, b.enabled);
        }
    }
};

QTEST_GUILESS_MAIN(MacImportTests)
#include "macimport_tests.moc"
