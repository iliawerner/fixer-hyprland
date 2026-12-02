#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSet>
#include <QTemporaryDir>
#include <QtTest>

#include <unistd.h>

#include "actions.h"
#include "fakes.h"
#include "result.h"
#include "starters.h"
#include "textutil.h"
#include "types.h"

using namespace fixer;
using fixer::test::TempHome;

namespace {

Action actionWithPrompt(const QString &prompt, OutputMode output = OutputMode::Replace) {
    Action action;
    action.file = "test";
    action.name = "Test";
    action.prompt = prompt;
    action.output = output;
    return action;
}

bool writeRaw(const QString &path, const QByteArray &content) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    return file.write(content) == content.size();
}

QByteArray readRaw(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return file.readAll();
}

QStringList filesOf(const QList<Action> &actions) {
    QStringList files;
    for (const Action &action : actions)
        files.append(action.file);
    return files;
}

bool sameAction(const Action &a, const Action &b) {
    return a.file == b.file && a.name == b.name && a.model == b.model && a.output == b.output
           && a.enabled == b.enabled && a.id == b.id && a.prompt == b.prompt && a.extraHeader == b.extraHeader;
}

} // namespace

class ActionsTests : public QObject {
    Q_OBJECT

private slots:
    // The prompt.

    void promptReplacesEveryTextPlaceholder() {
        const Action action = actionWithPrompt("A {text} B {text} C");
        QCOMPARE(buildPrompt(action, "x"), QString("A x B x C"));
    }

    void promptWithoutPlaceholderIsTheTemplateAlone() {
        const Action action = actionWithPrompt("Tell me a joke.");
        QCOMPARE(buildPrompt(action, "selected words"), QString("Tell me a joke."));
    }

    void promptKeepsPlaceholderInsideSelection() {
        const Action action = actionWithPrompt("Fix: {text}!");
        QCOMPARE(buildPrompt(action, "a {text} b"), QString("Fix: a {text} b!"));
    }

    void promptTrimsNothing() {
        const Action action = actionWithPrompt("  Fix:\n{text}  \n");
        QCOMPARE(buildPrompt(action, "\n  word  \n"), QString("  Fix:\n\n  word  \n  \n"));
    }

    void placeholdersAreLiteralAndCaseSensitive() {
        QVERIFY(actionWithPrompt("x {text} y").usesSelection());
        QVERIFY(!actionWithPrompt("x {Text} y").usesSelection());
        QVERIFY(!actionWithPrompt("x { text } y").usesSelection());
        QVERIFY(actionWithPrompt("say {voice}").usesVoice());
        QVERIFY(!actionWithPrompt("say {VOICE}").usesVoice());
        QVERIFY(!actionWithPrompt("say {text}").usesVoice());
    }

    void captureIsNeededForSelectionOrAppend() {
        QVERIFY(actionWithPrompt("{text}").needsCapture());
        QVERIFY(actionWithPrompt("joke", OutputMode::Append).needsCapture());
        QVERIFY(!actionWithPrompt("joke").needsCapture());
    }

    // The output.

    void replaceDeliversTheAnswer() {
        QCOMPARE(composeOutput(OutputMode::Replace, QString("source"), "answer"), QString("answer"));
        QCOMPARE(composeOutput(OutputMode::Replace, std::nullopt, "answer"), QString("answer"));
    }

    void appendJoinsSourceAndAnswerWithOneLineBreak() {
        QCOMPARE(composeOutput(OutputMode::Append, QString("source"), "answer"), QString("source\nanswer"));
        QCOMPARE(composeOutput(OutputMode::Append, QString("source\n"), "answer"), QString("source\n\nanswer"));
    }

    void appendWithoutSourceDeliversTheAnswer() {
        QCOMPARE(composeOutput(OutputMode::Append, std::nullopt, "answer"), QString("answer"));
        QCOMPARE(composeOutput(OutputMode::Append, QString(), "answer"), QString("answer"));
    }

    void answerIsNeverTrimmed() {
        QCOMPARE(composeOutput(OutputMode::Replace, std::nullopt, "  answer \n"), QString("  answer \n"));
        QCOMPARE(composeOutput(OutputMode::Append, QString(" s "), "\n a \n"), QString(" s \n\n a \n"));
    }

    // Parsing.

    void parseReadsFullHeader() {
        const QString text = "---\nname: Fix grammar\nmodel: models/gemini-3.6-flash\noutput: append\n"
                             "enabled: false\nid: 7B0E6C1A-3F52-4D8E-9A41-5C2D8E0F1B36\n---\nFix: {text}\n";
        const Result<Action> parsed = parseAction("fix-grammar.txt", text);
        QVERIFY(parsed.ok());
        const Action &action = parsed.value();
        QCOMPARE(action.file, QString("fix-grammar"));
        QCOMPARE(action.name, QString("Fix grammar"));
        QCOMPARE(action.model, QString("models/gemini-3.6-flash"));
        QCOMPARE(action.output, OutputMode::Append);
        QCOMPARE(action.enabled, false);
        QCOMPARE(action.id, QString("7B0E6C1A-3F52-4D8E-9A41-5C2D8E0F1B36"));
        QCOMPARE(action.prompt, QString("Fix: {text}"));
        QVERIFY(action.extraHeader.isEmpty());
    }

    void parseWithoutHeaderIsAllPrompt() {
        const Result<Action> parsed = parseAction("joke.txt", "name: not a header\nTell a joke.\n");
        QVERIFY(parsed.ok());
        QCOMPARE(parsed.value().name, QString("joke"));
        QCOMPARE(parsed.value().model, QString());
        QCOMPARE(parsed.value().output, OutputMode::Replace);
        QCOMPARE(parsed.value().enabled, true);
        QCOMPARE(parsed.value().prompt, QString("name: not a header\nTell a joke."));
    }

    void parseNeedsTheFenceExactlyOnTheFirstLine() {
        const Result<Action> parsed = parseAction("a.txt", "--- \nname: X\n---\nBody");
        QVERIFY(parsed.ok());
        QCOMPARE(parsed.value().name, QString("a"));
        QCOMPARE(parsed.value().prompt, QString("--- \nname: X\n---\nBody"));
    }

    void parseAcceptsByteOrderMarkAndWindowsLineEnds() {
        const QByteArray bytes = "\xEF\xBB\xBF---\r\nname: Shout\r\noutput: replace\r\n---\r\nLOUDER: {text}\r\nNOW\r\n";
        const Result<Action> parsed = parseAction("shout.txt", QString::fromUtf8(bytes));
        QVERIFY(parsed.ok());
        QCOMPARE(parsed.value().name, QString("Shout"));
        QCOMPARE(parsed.value().prompt, QString("LOUDER: {text}\nNOW"));
    }

    void parseMatchesKnownKeysWithoutRegardToCase() {
        const Result<Action> parsed = parseAction("a.txt", "---\nOutput: Append\nEnabled: FALSE\n---\nP");
        QVERIFY(parsed.ok());
        QCOMPARE(parsed.value().output, OutputMode::Append);
        QCOMPARE(parsed.value().enabled, false);
        QVERIFY(parsed.value().extraHeader.isEmpty());
    }

    void parseSplitsAtFirstColonAndTrims() {
        const Result<Action> parsed = parseAction("a.txt", "---\n  name  :  Time: now  \n---\nP");
        QVERIFY(parsed.ok());
        QCOMPARE(parsed.value().name, QString("Time: now"));
    }

    void parseKeepsUnknownKeysInOrderAndWritesThemBack() {
        const QString text = "---\nzeta: 1\nname: N\nalpha: two: 2\nzeta: 3\n---\nP {text}\n";
        const Result<Action> parsed = parseAction("n.txt", text);
        QVERIFY(parsed.ok());
        const QList<QPair<QString, QString>> expected{{"zeta", "1"}, {"alpha", "two: 2"}, {"zeta", "3"}};
        QCOMPARE(parsed.value().extraHeader, expected);
        const QString written = serializeAction(parsed.value());
        QVERIFY(written.indexOf("zeta: 1\nalpha: two: 2\nzeta: 3\n") > 0);
        const Result<Action> again = parseAction("n.txt", written);
        QVERIFY(again.ok());
        QVERIFY(sameAction(again.value(), parsed.value()));
    }

    void parseRemovesBlankLinesAroundPromptOnly() {
        const Result<Action> parsed = parseAction("a.txt", "---\nname: A\n---\n\n   \nFirst  \n\n  second\n\n \n");
        QVERIFY(parsed.ok());
        QCOMPARE(parsed.value().prompt, QString("First  \n\n  second"));
    }

    void parseErrorsNameFileAndLine_data() {
        QTest::addColumn<QString>("text");
        QTest::addColumn<int>("line");
        QTest::addColumn<QString>("message");
        QTest::newRow("bad output") << "---\nname: X\noutput: sideways\n---\nP" << 3
                                    << "fix-grammar.txt, line 3: output must be replace or append.";
        QTest::newRow("bad enabled") << "---\nenabled: yes\n---\nP" << 2
                                     << "fix-grammar.txt, line 2: enabled must be true or false.";
        QTest::newRow("bad model") << "---\nmodel: models/gemini flash\n---\nP" << 2
                                   << "fix-grammar.txt, line 2: the model must be a model id such as "
                                      "models/gemini-3.6-flash.";
        QTest::newRow("no colon") << "---\nname: X\n\nname X\n---\nP" << 4
                                  << "fix-grammar.txt, line 4: a header line must read key: value.";
        QTest::newRow("empty key") << "---\n: value\n---\nP" << 2
                                   << "fix-grammar.txt, line 2: a header line must read key: value.";
        QTest::newRow("unclosed") << "---\nname: X\nP" << 1
                                  << "fix-grammar.txt, line 1: the header is not closed with ---.";
        QTest::newRow("duplicate") << "---\nname: A\noutput: replace\nName: B\n---\nP" << 4
                                   << "fix-grammar.txt, line 4: name is given twice.";
        QTest::newRow("empty prompt") << "---\nname: X\n---\n\n  \n" << 0 << "fix-grammar.txt: the prompt is empty.";
        QTest::newRow("empty file") << "" << 0 << "fix-grammar.txt: the prompt is empty.";
        QTest::newRow("line after bom and crlf") << "\xEF\xBB\xBF---\r\nname: A\r\noutput: x\r\n---\r\nP" << 3
                                                 << "fix-grammar.txt, line 3: output must be replace or append.";
    }

    void parseErrorsNameFileAndLine() {
        QFETCH(QString, text);
        QFETCH(int, line);
        QFETCH(QString, message);
        ActionProblem problem;
        const Result<Action> parsed = parseAction("fix-grammar.txt", text, &problem);
        QVERIFY(!parsed.ok());
        QCOMPARE(parsed.error().code, ErrorCode::ActionInvalid);
        QCOMPARE(parsed.error().message, message);
        QCOMPARE(problem.file, QString("fix-grammar.txt"));
        QCOMPARE(problem.line, line);
        QVERIFY(message.endsWith(": " + problem.message));
    }

    // Writing.

    void serializeWritesHeaderInOrderThenPrompt() {
        Action action = actionWithPrompt("Do: {text}", OutputMode::Append);
        action.model = "models/m";
        action.id = "ABC";
        action.enabled = false;
        action.extraHeader = {{"color", "blue"}};
        QCOMPARE(serializeAction(action), QString("---\nname: Test\nmodel: models/m\noutput: append\nenabled: false\n"
                                                  "id: ABC\ncolor: blue\n---\nDo: {text}\n"));
    }

    void serializeLeavesOutEmptyModelAndId() {
        const Action action = actionWithPrompt("P");
        QCOMPARE(serializeAction(action), QString("---\nname: Test\noutput: replace\nenabled: true\n---\nP\n"));
    }

    void serializeThenParseGivesTheSameAction() {
        Action action = actionWithPrompt("Line one {text}\n\n  indented line  ", OutputMode::Append);
        action.model = "models/gemini-3.6-pro";
        action.id = "7B0E6C1A-3F52-4D8E-9A41-5C2D8E0F1B36";
        action.enabled = false;
        action.extraHeader = {{"x-note", "keep me"}, {"x-other", ""}};
        const Result<Action> parsed = parseAction("test.txt", serializeAction(action));
        QVERIFY(parsed.ok());
        QVERIFY(sameAction(parsed.value(), action));
    }

    // The store.

    void listSortsByFileNameWithoutRegardToCase() {
        TempHome home;
        const ActionStore store(home.paths.actionsDir);
        for (const QString &name : QStringList({"beta", "Alpha", "gamma", "alpha-2", "Delta"}))
            QVERIFY(writeRaw(store.pathFor(name), "P {text}\n"));
        const ActionStore::Listing listing = store.list();
        QCOMPARE(filesOf(listing.actions), QStringList({"Alpha", "alpha-2", "beta", "Delta", "gamma"}));
        QVERIFY(listing.problems.isEmpty());
    }

    void listReportsUnusableNamesAndBrokenFiles() {
        TempHome home;
        const ActionStore store(home.paths.actionsDir);
        QVERIFY(writeRaw(store.pathFor("good"), "P\n"));
        QVERIFY(writeRaw(home.paths.actionsDir + "/Fix grammar.txt", "P\n"));
        QVERIFY(writeRaw(store.pathFor("broken"), "---\noutput: maybe\n---\nP\n"));
        const ActionStore::Listing listing = store.list();
        QCOMPARE(filesOf(listing.actions), QStringList({"good"}));
        QCOMPARE(listing.problems.size(), 2);
        QCOMPARE(listing.problems.at(0).file, QString("broken.txt"));
        QCOMPARE(listing.problems.at(0).line, 2);
        QCOMPARE(listing.problems.at(0).message, QString("output must be replace or append."));
        QCOMPARE(listing.problems.at(1).file, QString("Fix grammar.txt"));
        QCOMPARE(listing.problems.at(1).line, 0);
        QCOMPARE(listing.problems.at(1).message,
                 QString("\"Fix grammar\" is not a usable action name: use Latin letters, digits and dashes."));
    }

    void listReportsFileThatCannotBeRead() {
        if (::geteuid() == 0)
            QSKIP("root reads every file, so an unreadable file cannot be made");
        TempHome home;
        const ActionStore store(home.paths.actionsDir);
        QVERIFY(writeRaw(store.pathFor("secret"), "P\n"));
        QVERIFY(QFile::setPermissions(store.pathFor("secret"), QFileDevice::Permissions()));
        const ActionStore::Listing listing = store.list();
        QVERIFY(listing.actions.isEmpty());
        QCOMPARE(listing.problems.size(), 1);
        QCOMPARE(listing.problems.at(0).file, QString("secret.txt"));
        QCOMPARE(listing.problems.at(0).message, QString("the file could not be read."));
    }

    void listIgnoresOtherFilesAndFolders() {
        TempHome home;
        const ActionStore store(home.paths.actionsDir);
        QVERIFY(writeRaw(store.pathFor("real"), "P\n"));
        QVERIFY(writeRaw(home.paths.actionsDir + "/notes.md", "P\n"));
        QVERIFY(writeRaw(home.paths.actionsDir + "/real.txt~", "P\n"));
        QVERIFY(QDir().mkpath(home.paths.actionsDir + "/folder.txt"));
        const ActionStore::Listing listing = store.list();
        QCOMPARE(filesOf(listing.actions), QStringList({"real"}));
        QVERIFY(listing.problems.isEmpty());
    }

    void listOfMissingFolderIsEmpty() {
        TempHome home;
        const ActionStore::Listing listing = ActionStore(home.paths.actionsDir).list();
        QVERIFY(listing.actions.isEmpty());
        QVERIFY(listing.problems.isEmpty());
    }

    void loadReadsTheNamedFile() {
        TempHome home;
        const ActionStore store(home.paths.actionsDir);
        QVERIFY(writeRaw(store.pathFor("shout"), "---\nname: Shout\nenabled: false\n---\nSay {voice}\n"));
        const Result<Action> loaded = store.load("shout");
        QVERIFY(loaded.ok());
        QCOMPARE(loaded.value().file, QString("shout"));
        QCOMPARE(loaded.value().name, QString("Shout"));
        QCOMPARE(loaded.value().enabled, false);
        QVERIFY(loaded.value().usesVoice());
    }

    void loadOfMissingOrUnusableNameIsNotFound_data() {
        QTest::addColumn<QString>("name");
        QTest::newRow("missing") << "nothing";
        QTest::newRow("path") << "../actions/good";
        QTest::newRow("leading dash") << "-good";
        QTest::newRow("empty") << "";
    }

    void loadOfMissingOrUnusableNameIsNotFound() {
        QFETCH(QString, name);
        TempHome home;
        const ActionStore store(home.paths.actionsDir);
        QVERIFY(writeRaw(store.pathFor("good"), "P\n"));
        const Result<Action> loaded = store.load(name);
        QVERIFY(!loaded.ok());
        QCOMPARE(loaded.error().code, ErrorCode::ActionNotFound);
        QCOMPARE(loaded.error().message,
                 QString("There is no action named \"%1\". Run fixer actions to see them.").arg(name));
    }

    void loadOfBrokenFileIsInvalid() {
        TempHome home;
        const ActionStore store(home.paths.actionsDir);
        QVERIFY(writeRaw(store.pathFor("broken"), "---\nname: X\n"));
        const Result<Action> loaded = store.load("broken");
        QVERIFY(!loaded.ok());
        QCOMPARE(loaded.error().code, ErrorCode::ActionInvalid);
        QCOMPARE(loaded.error().message, QString("broken.txt, line 1: the header is not closed with ---."));
    }

    void saveCreatesFolderAndRefusesToOverwrite() {
        TempHome home;
        const ActionStore store(home.paths.actionsDir);
        Action action = actionWithPrompt("First {text}");
        QVERIFY(store.save(action, false).ok());
        QCOMPARE(readRaw(store.pathFor("test")), serializeAction(action).toUtf8());

        action.prompt = "Second {text}";
        const VoidResult refused = store.save(action, false);
        QVERIFY(!refused.ok());
        QCOMPARE(refused.error().code, ErrorCode::Usage);
        QCOMPARE(refused.error().message, QString("test.txt already exists."));
        QCOMPARE(store.load("test").value().prompt, QString("First {text}"));

        QVERIFY(store.save(action, true).ok());
        QCOMPARE(store.load("test").value().prompt, QString("Second {text}"));
    }

    void saveRefusesUnusableFileName() {
        TempHome home;
        const ActionStore store(home.paths.actionsDir);
        Action action = actionWithPrompt("P");
        action.file = "../escape";
        const VoidResult refused = store.save(action, true);
        QVERIFY(!refused.ok());
        QCOMPARE(refused.error().code, ErrorCode::Usage);
        QVERIFY(!QFileInfo::exists(home.paths.configDir + "/escape.txt"));
    }

    void firstRunCreatesFixGrammarInMissingFolder() {
        TempHome home;
        const ActionStore store(home.paths.actionsDir);
        const Result<bool> created = store.ensureFirstRun();
        QVERIFY(created.ok());
        QVERIFY(created.value());
        const ActionStore::Listing listing = store.list();
        QCOMPARE(filesOf(listing.actions), QStringList({"fix-grammar"}));
        QVERIFY(sameAction(listing.actions.first(), firstStarterAction()));
    }

    void firstRunCreatesFixGrammarInEmptyFolder() {
        TempHome home;
        QVERIFY(QDir().mkpath(home.paths.actionsDir));
        const ActionStore store(home.paths.actionsDir);
        const Result<bool> created = store.ensureFirstRun();
        QVERIFY(created.ok());
        QVERIFY(created.value());
        QVERIFY(QFileInfo::exists(store.pathFor("fix-grammar")));
    }

    void firstRunLeavesFolderWithFilesAlone() {
        TempHome home;
        const ActionStore store(home.paths.actionsDir);
        QVERIFY(writeRaw(home.paths.actionsDir + "/Not usable.txt", "P\n"));
        const Result<bool> created = store.ensureFirstRun();
        QVERIFY(created.ok());
        QVERIFY(!created.value());
        QVERIFY(!QFileInfo::exists(store.pathFor("fix-grammar")));
        QCOMPARE(QDir(home.paths.actionsDir).entryList(QDir::Files), QStringList({"Not usable.txt"}));
    }

    void firstRunTwiceCreatesOnlyOnce() {
        TempHome home;
        const ActionStore store(home.paths.actionsDir);
        QVERIFY(store.ensureFirstRun().value());
        const Result<bool> again = store.ensureFirstRun();
        QVERIFY(again.ok());
        QVERIFY(!again.value());
    }

    // The starters.

    void startersAreTheTenMacActionsInOrder() {
        const QList<Action> starters = starterActions();
        QCOMPARE(starters.size(), 10);
        QStringList names;
        for (const Action &action : starters)
            names.append(action.name);
        QCOMPARE(names, QStringList({"Fix grammar", QString::fromUtf8("Translate \xE2\x86\x92 English"), "Summarize",
                                     "Professional tone", "Explain simply", "Shorten", "Bullet points", "Reply draft",
                                     "Make friendly", "Key takeaways"}));
        QCOMPARE(QSet<QString>(names.begin(), names.end()).size(), 10);
        QCOMPARE(starters.at(1).file, QString("translate-english"));
    }

    void everyStarterUsesSelectionAndHasUsableFileName() {
        QSet<QString> files;
        for (const Action &action : starterActions()) {
            QVERIFY2(action.usesSelection(), qPrintable(action.name));
            QVERIFY2(isValidActionName(action.file), qPrintable(action.file));
            QCOMPARE(action.file, slugify(action.name));
            QVERIFY(action.model.isEmpty());
            QVERIFY(action.id.isEmpty());
            QVERIFY(action.enabled);
            QVERIFY(action.extraHeader.isEmpty());
            files.insert(action.file);
        }
        QCOMPARE(files.size(), 10);
    }

    void onlyReplyDraftAppends() {
        for (const Action &action : starterActions())
            QCOMPARE(action.output == OutputMode::Append, action.name == QString("Reply draft"));
    }

    void firstStarterIsFixGrammar() {
        const Action first = firstStarterAction();
        QCOMPARE(first.file, QString("fix-grammar"));
        QCOMPARE(first.prompt,
                 QString("Fix grammar and make it sound simple and natural: {text}. Return only the corrected text."));
        QVERIFY(sameAction(first, starterActions().first()));
    }

    void everyStarterSurvivesAFileRoundTrip() {
        for (const Action &action : starterActions()) {
            const Result<Action> parsed = parseAction(action.file + ".txt", serializeAction(action));
            QVERIFY(parsed.ok());
            QVERIFY2(sameAction(parsed.value(), action), qPrintable(action.name));
        }
    }
};

QTEST_GUILESS_MAIN(ActionsTests)
#include "actions_tests.moc"
