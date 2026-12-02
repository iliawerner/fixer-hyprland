#include <fcntl.h>
#include <sys/stat.h>
#include <time.h>
#include <QtTest>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>

#include <optional>

#include "actions.h"
#include "cancel.h"
#include "config.h"
#include "fakes.h"
#include "history.h"
#include "localizer.h"
#include "messages.h"
#include "runner.h"
#include "textutil.h"

using namespace fixer;
using namespace fixer::test;

namespace {

const QByteArray previousClipboard("the user's own clipboard");
const QByteArray selectedText("teh selected text");
const QString answerText("the selected text, fixed");
const QString fixName("Fix grammar");
const QString fixTemplate("Fix grammar: {text}");
const QString hyprlandAnswer("error: =[C]:-1: send_key_state: key not found");

// One run's world: a temporary home with real action and history folders,
// and fakes for everything else. The window has text selected and the
// clipboard holds something of the user's, as at a real hotkey press.
struct Fixture {
    TempHome home;
    FakeClock clock;
    FakeDesktop desktop{clock};
    FakeModelClient model{clock};
    FakeSecretStore secrets;
    ActionStore actions{home.paths.actionsDir};
    ScriptedHistoryStore history{home.paths.historyDir, clock};
    FakeNotifier notifier;
    FakeNotifier disclosure;
    FakeRunLock lock;
    CancelToken token;
    Messages messages{Localizer("en")};
    Config config;
    bool withDisclosure = true;

    Fixture() {
        desktop.selection = selectedText;
        desktop.clipboard = textContent(previousClipboard);
        model.answer = GenerateResult{GenerateResult::Kind::Success, answerText, "STOP", {}};
        addAction("fix", fixName, fixTemplate);
    }

    bool addAction(const QString &file, const QString &name, const QString &prompt,
                   OutputMode output = OutputMode::Replace, bool enabled = true) {
        Action action;
        action.file = file;
        action.name = name;
        action.prompt = prompt;
        action.output = output;
        action.enabled = enabled;
        return actions.save(action, true).ok();
    }

    bool addRawActionFile(const QString &file, const QByteArray &text) {
        if (!QDir().mkpath(home.paths.actionsDir))
            return false;
        QFile out(actions.pathFor(file));
        return out.open(QIODevice::WriteOnly) && out.write(text) == text.size();
    }

    RunnerDeps deps() {
        RunnerDeps d;
        d.desktop = &desktop;
        d.model = &model;
        d.secrets = &secrets;
        d.actions = &actions;
        d.history = &history;
        d.notifier = &notifier;
        d.disclosure = withDisclosure ? &disclosure : nullptr;
        d.lock = &lock;
        d.clock = &clock;
        d.cancel = &token;
        d.messages = &messages;
        d.config = config;
        d.paths = home.paths;
        return d;
    }

    RunOutcome run(const QString &name = "fix") {
        Runner runner(deps());
        return runner.run(name);
    }

    RunOutcome retry(const QString &historyId) {
        Runner runner(deps());
        return runner.retry(historyId);
    }

    HistoryEntry entry(const QString &id) const {
        const Result<HistoryEntry> loaded = history.load(id);
        return loaded.ok() ? loaded.value() : HistoryEntry{};
    }

    // A finished or running entry written straight to disk, as an earlier
    // run would have left it.
    HistoryEntry storeEntry(EntryStatus status, EntryStage stage) {
        HistoryEntry stored = history.begin();
        stored.action = ActionSnapshot{"fix", {}, fixName, fixTemplate, "models/gemini-3.6-flash", OutputMode::Replace};
        stored.sourceText = "older text";
        stored.status = status;
        stored.stage = stage;
        history.save(stored);
        return stored;
    }

    const Notice &lastNotice() const { return notifier.shown.last(); }
    QString lastBody() const { return notifier.shown.isEmpty() ? QString() : notifier.shown.last().body; }

    bool clipboardIs(const QByteArray &text) const {
        return desktop.clipboard.kind == ClipboardContent::Kind::Text && desktop.clipboard.data == text;
    }

    // Nothing on the desktop changed: no key, no clipboard read or write. The
    // window query is read-only and allowed.
    bool desktopUntouched() const { return desktop.log.isEmpty() && desktop.writes.isEmpty(); }
};

std::optional<QStringList> retryCommand(const Notice &notice) {
    for (const NoticeAction &action : notice.actions)
        if (action.label == QString("Retry"))
            return action.command;
    return std::nullopt;
}

// Every run that took the lock gives it back exactly once, hands its
// notifications over and leaves no key down.
void verifyCleanEnd(const Fixture &f, int runs = 1) {
    QCOMPARE(f.lock.releases, runs);
    QVERIFY(!f.lock.held);
    QVERIFY(f.desktop.held.isEmpty());
    QVERIFY(f.notifier.flushes >= runs);
}

} // namespace

class RunnerTests : public QObject {
    Q_OBJECT

private slots:
    void replacePastesTheAnswerAndRestoresTheClipboard();
    void entryIsOnDiskBeforeTheRequestAndTheResultBeforeThePaste();
    void appendPastesSourceLineBreakAndAnswer();
    void noSelectionForATextActionAsksNothingAndWritesNoEntry();
    void appendWithoutTextOrSelectionSendsTheTemplateAndPastesWithoutVerification();
    void windowChangedDuringTheRequestLeavesTheResultOnTheClipboard();
    void otherSelectionDuringTheRequestLeavesTheResultOnTheClipboard();
    void terminalIsCopiedWithTerminalCopyAndNeverPasted();
    void busyTouchesNothingAndNamesTheRunningAction();
    void lockThatCannotBeTakenIsAnInternalError();
    void cancelDuringTheRequestSavesACancelledEntry();
    void cancelBeforeTheCaptureWritesNoEntry();
    void cancelDuringDeliveryKeepsTheResultAndRestoresTheClipboard();
    void failedModelOffersRetryAndRetryOnlyFillsTheClipboard();
    void incompleteAnswerIsKeptInHistoryAndNotDelivered();
    void historyWriteFailuresStopBeforeSendingOrPasting();
    void missingKeyOrKeyringErrorStopsBeforeTheDesktopChanges();
    void invalidModelIdStopsTheRun();
    void unsupportedDesktopNeverAsksForTheLock();
    void missingActiveWindowStopsBeforeTheKeyring();
    void unusableActionsStopWithTheirErrors();
    void keyRejectedAtCaptureIsStoredWithoutRetry();
    void keyRejectedAtPasteLeavesTheResultCopied();
    void captureFailuresStopWithTheirErrors();
    void clipboardThatCannotBeWrittenLeavesTheResultInHistory();
    void staleRunIsMarkedInterrupted();
    void noticesNeverShowTheUsersText();
    void bytesSurviveTheRoundTrip();
    void disclosureIsShownOnceAndOnlyWithANotifier();
    void disclosureThatWasNotHandedOverIsShownAgain();
    void missingToolIsShownAsANotificationWithoutTheLock();
    void voiceIsNamedBeforeSwitchedOff();
    void lateCopyAfterNoSelectionDoesNotReplaceTheClipboard();
    void lateCopyAfterARejectedKeyDoesNotReplaceTheClipboard();
    void lateCopyAfterACancelledCaptureDoesNotReplaceTheClipboard();
    void unconfirmedPasteIsStoredAndToldApart();
    void disclosureIsNotWaitedForBeforeTheRequest();
    void unconfirmedCaptureKeyGoesOnWithACopyAndStopsWithoutOne();
    void rejectedVerificationKeyLeavesTheResultGuardedAfterTheNotice();
    void unconfirmedVerificationKeyWithoutACopyIsToldApart();
    void lateCopyAfterAClipboardErrorDuringCaptureDoesNotReplaceTheClipboard();
    void noticeComesBeforeTheWaitForALateCopy();
    void failingToSaveTheOutcomeChangesNothing();
    void resultThatCanBeNeitherSavedNorCopiedSaysSo();
    void cancellationsAfterWorkingAndBeforeDeliveryKeepTheEntry();
    void keyRejectedAtCaptureIsReportedEvenWhenItsEntryCannotBeSaved();
    void clipboardErrorAtDeliveryIsKeptInTheEntry();
    void lateCopyAfterACancelledDeliveryDoesNotReplaceTheUsersClipboard();
    void selectionOverTheLimitIsRefused();
    void expiredHistoryIsDeletedAtTheEnd();
    void expiredHistoryIsKeptWhileTheRetentionIsInDoubt();
    void expiredHistoryIsKeptWhenTheSettingsFileShowedUpDuringTheRun();
    void expiredHistoryIsKeptWhenTheRetentionWasChangedDuringTheRun();
    void retryRepeatsTheNewestEntryAndRespectsTheLock();
    void outcomeJsonHasTheDocumentedKeys();
    void outcomeNamesAndExitCodes();
};

void RunnerTests::replacePastesTheAnswerAndRestoresTheClipboard() {
    Fixture f;

    const RunOutcome outcome = f.run();

    QCOMPARE(outcome.kind, RunOutcome::Kind::PasteSent);
    QCOMPARE(outcome.exitCode(), 0);
    QCOMPARE(outcome.actionFile, QString("fix"));
    QCOMPARE(outcome.actionName, fixName);
    QCOMPARE(f.desktop.pasted, QList<QByteArray>{answerText.toUtf8()});
    QVERIFY(f.clipboardIs(previousClipboard));

    QCOMPARE(f.model.requests.size(), 1);
    QCOMPARE(f.model.requests[0].prompt, "Fix grammar: " + QString::fromUtf8(selectedText));
    QCOMPARE(f.model.requests[0].model, Config().defaultModel);
    QCOMPARE(f.model.requests[0].apiKey, QString("test-key-not-real"));

    const HistoryEntry entry = f.entry(outcome.historyId);
    QCOMPARE(entry.id, outcome.historyId);
    QCOMPARE(entry.status, EntryStatus::Succeeded);
    QCOMPARE(entry.stage, EntryStage::Delivery);
    QCOMPARE(entry.delivery, std::optional<DeliveryOutcome>(DeliveryOutcome::PasteSent));
    QCOMPARE(entry.sourceText, QString::fromUtf8(selectedText));
    QCOMPARE(entry.prompt, "Fix grammar: " + QString::fromUtf8(selectedText));
    QCOMPARE(entry.result, answerText);
    QVERIFY(entry.errorMessage.isEmpty());
    QCOMPARE(entry.action.file, QString("fix"));
    QCOMPARE(entry.action.name, fixName);
    QCOMPARE(entry.action.promptTemplate, fixTemplate);
    QCOMPARE(entry.action.modelName, Config().defaultModel);
    QCOMPARE(entry.action.outputMode, OutputMode::Replace);
    QCOMPARE(entry.windowClass, QString("chromium"));
    QCOMPARE(entry.windowTitle, QString("A private title"));

    QCOMPARE(f.lastNotice().headline, fixName);
    QCOMPARE(f.lastBody(), QString("Paste sent"));
    QCOMPARE(f.lock.describedAction, fixName);
    QCOMPARE(f.lock.describedHistoryId, outcome.historyId);
    verifyCleanEnd(f);
}

void RunnerTests::entryIsOnDiskBeforeTheRequestAndTheResultBeforeThePaste() {
    Fixture f;
    bool entryBeforeRequest = false;
    bool resultBeforePaste = false;
    f.model.onRequest = [&] {
        const std::optional<HistoryEntry> onDisk = f.history.latest();
        entryBeforeRequest = onDisk && onDisk->status == EntryStatus::Running &&
                             onDisk->stage == EntryStage::Generation &&
                             onDisk->sourceText == QString::fromUtf8(selectedText) &&
                             onDisk->prompt == f.model.requests.last().prompt && onDisk->result.isEmpty();
    };
    f.desktop.onEvent = [&](const QString &line) {
        if (line != QString("press Paste"))
            return;
        const std::optional<HistoryEntry> onDisk = f.history.latest();
        resultBeforePaste = onDisk && onDisk->result == answerText && onDisk->stage == EntryStage::Delivery &&
                            onDisk->status == EntryStatus::Running;
    };

    const RunOutcome outcome = f.run();

    QCOMPARE(outcome.kind, RunOutcome::Kind::PasteSent);
    QVERIFY(entryBeforeRequest);
    QVERIFY(resultBeforePaste);
    QCOMPARE(f.entry(outcome.historyId).status, EntryStatus::Succeeded);
    QCOMPARE(f.lastBody(), QString("Paste sent"));
    verifyCleanEnd(f);
}

void RunnerTests::appendPastesSourceLineBreakAndAnswer() {
    Fixture f;
    QVERIFY(f.addAction("continue", "Continue", "Continue this: {text}", OutputMode::Append));

    const RunOutcome outcome = f.run("continue");

    const QByteArray expected = selectedText + "\n" + answerText.toUtf8();
    QCOMPARE(outcome.kind, RunOutcome::Kind::PasteSent);
    QCOMPARE(f.desktop.pasted, QList<QByteArray>{expected});
    QVERIFY(f.clipboardIs(previousClipboard));
    const HistoryEntry entry = f.entry(outcome.historyId);
    QCOMPARE(entry.result, QString::fromUtf8(expected));
    QCOMPARE(entry.status, EntryStatus::Succeeded);
    QCOMPARE(entry.delivery, std::optional<DeliveryOutcome>(DeliveryOutcome::PasteSent));
    QCOMPARE(entry.action.outputMode, OutputMode::Append);
    QCOMPARE(f.lastBody(), QString("Paste sent"));
    verifyCleanEnd(f);
}

void RunnerTests::noSelectionForATextActionAsksNothingAndWritesNoEntry() {
    Fixture f;
    f.desktop.selection.reset();

    const RunOutcome outcome = f.run();

    QCOMPARE(outcome.kind, RunOutcome::Kind::NoSelection);
    QCOMPARE(outcome.exitCode(), 1);
    QVERIFY(outcome.historyId.isEmpty());
    QVERIFY(f.model.requests.isEmpty());
    QVERIFY(f.history.list().isEmpty());
    QVERIFY(f.clipboardIs(previousClipboard));
    QVERIFY(f.desktop.pasted.isEmpty());
    QCOMPARE(f.lastBody(), QString("No text selected"));
    QVERIFY(f.disclosure.shown.isEmpty());
    verifyCleanEnd(f);
}

void RunnerTests::appendWithoutTextOrSelectionSendsTheTemplateAndPastesWithoutVerification() {
    Fixture f;
    QVERIFY(f.addAction("haiku", "Haiku", "Write a haiku about autumn.", OutputMode::Append));
    f.desktop.selection.reset();

    const RunOutcome outcome = f.run("haiku");

    QCOMPARE(outcome.kind, RunOutcome::Kind::PasteSent);
    QCOMPARE(f.model.requests.size(), 1);
    QCOMPARE(f.model.requests[0].prompt, QString("Write a haiku about autumn."));
    QCOMPARE(f.desktop.pasted, QList<QByteArray>{answerText.toUtf8()});
    // The one Copy is the capture that found nothing; delivery did not verify.
    QCOMPARE(f.desktop.presses(Key::Copy), 1);
    const HistoryEntry entry = f.entry(outcome.historyId);
    QVERIFY(entry.sourceText.isEmpty());
    QCOMPARE(entry.result, answerText);
    QCOMPARE(entry.status, EntryStatus::Succeeded);
    QCOMPARE(f.lastBody(), QString("Paste sent"));
    verifyCleanEnd(f);
}

void RunnerTests::windowChangedDuringTheRequestLeavesTheResultOnTheClipboard() {
    Fixture f;
    f.model.onRequest = [&] { f.desktop.window.address = "0x55e400002000"; };

    const RunOutcome outcome = f.run();

    QCOMPARE(outcome.kind, RunOutcome::Kind::Copied);
    QCOMPARE(outcome.reason, DeliveryReason::WindowChanged);
    QCOMPARE(outcome.exitCode(), 0);
    QVERIFY(outcome.detail.isEmpty());
    QVERIFY(f.desktop.pasted.isEmpty());
    QVERIFY(f.clipboardIs(answerText.toUtf8()));
    QCOMPARE(f.desktop.clipboardMark, ClipboardMark::Plain);
    const HistoryEntry entry = f.entry(outcome.historyId);
    QCOMPARE(entry.status, EntryStatus::Succeeded);
    QCOMPARE(entry.delivery, std::optional<DeliveryOutcome>(DeliveryOutcome::Copied));
    QCOMPARE(entry.result, answerText);
    QVERIFY(f.lastBody().startsWith("Done — paste with Super+V"));
    QVERIFY(f.lastBody().contains("The window changed."));
    verifyCleanEnd(f);
}

void RunnerTests::otherSelectionDuringTheRequestLeavesTheResultOnTheClipboard() {
    Fixture f;
    f.model.onRequest = [&] { f.desktop.selection = QByteArray("something else entirely"); };

    const RunOutcome outcome = f.run();

    QCOMPARE(outcome.kind, RunOutcome::Kind::Copied);
    QCOMPARE(outcome.reason, DeliveryReason::SelectionChanged);
    QVERIFY(f.desktop.pasted.isEmpty());
    QVERIFY(f.clipboardIs(answerText.toUtf8()));
    const HistoryEntry entry = f.entry(outcome.historyId);
    QCOMPARE(entry.status, EntryStatus::Succeeded);
    QCOMPARE(entry.delivery, std::optional<DeliveryOutcome>(DeliveryOutcome::Copied));
    QVERIFY(f.lastBody().contains("Other text is selected now."));
    verifyCleanEnd(f);
}

void RunnerTests::terminalIsCopiedWithTerminalCopyAndNeverPasted() {
    Fixture f;
    f.desktop.window.windowClass = "Alacritty";
    f.desktop.window.tags = QStringList{"terminal"};

    const RunOutcome outcome = f.run();

    QCOMPARE(outcome.kind, RunOutcome::Kind::Copied);
    QCOMPARE(outcome.reason, DeliveryReason::Terminal);
    QCOMPARE(f.desktop.presses(Key::TerminalCopy), 1);
    QCOMPARE(f.desktop.presses(Key::Copy), 0);
    QCOMPARE(f.desktop.presses(Key::Paste), 0);
    QCOMPARE(f.desktop.presses(Key::TerminalPaste), 0);
    QVERIFY(f.desktop.pasted.isEmpty());
    QVERIFY(f.clipboardIs(answerText.toUtf8()));
    QCOMPARE(f.model.requests[0].prompt, "Fix grammar: " + QString::fromUtf8(selectedText));
    const HistoryEntry entry = f.entry(outcome.historyId);
    QCOMPARE(entry.delivery, std::optional<DeliveryOutcome>(DeliveryOutcome::Copied));
    QCOMPARE(entry.windowClass, QString("Alacritty"));
    QVERIFY(f.lastBody().contains("Fixer does not paste into terminals."));
    verifyCleanEnd(f);
}

void RunnerTests::busyTouchesNothingAndNamesTheRunningAction() {
    Fixture f;
    f.lock.next = RunLock::Attempt{RunLock::State::Busy, RunInfo{4242, "Translate", "abc"}, {}};

    const RunOutcome outcome = f.run();

    QCOMPARE(outcome.kind, RunOutcome::Kind::Busy);
    QCOMPARE(outcome.exitCode(), 1);
    QVERIFY(outcome.error.has_value());
    QCOMPARE(outcome.error->code, ErrorCode::Busy);
    QCOMPARE(outcome.error->message, QString("Another run is in progress."));
    QVERIFY(f.desktopUntouched());
    QCOMPARE(f.secrets.lookups, 0);
    QVERIFY(f.model.requests.isEmpty());
    QVERIFY(f.history.list().isEmpty());
    QCOMPARE(f.notifier.shown.size(), 1);
    QCOMPARE(f.lastNotice().headline, QString("Fixer"));
    QCOMPARE(f.lastBody(), QString("Busy: Translate"));
    QCOMPARE(f.notifier.flushes, 1);
    QCOMPARE(f.lock.releases, 0);
}

void RunnerTests::lockThatCannotBeTakenIsAnInternalError() {
    Fixture f;
    f.lock.next = RunLock::Attempt{RunLock::State::Failed, {}, "The lock file /run/x could not be used."};

    const RunOutcome outcome = f.run();

    QCOMPARE(outcome.kind, RunOutcome::Kind::Failed);
    QCOMPARE(outcome.error->code, ErrorCode::Internal);
    QCOMPARE(outcome.error->message, QString("The run lock could not be taken: the lock file /run/x could not be used."));
    QVERIFY(f.desktopUntouched());
    QCOMPARE(f.lastNotice().headline, QString("fix"));
    QVERIFY(!retryCommand(f.lastNotice()));
    QCOMPARE(f.notifier.flushes, 1);
    QCOMPARE(f.lock.releases, 0);
}

void RunnerTests::cancelDuringTheRequestSavesACancelledEntry() {
    Fixture f;
    f.model.onRequest = [&] { f.clock.after(300, [&] { f.token.cancel(); }); };

    const RunOutcome outcome = f.run();

    QCOMPARE(outcome.kind, RunOutcome::Kind::Cancelled);
    QCOMPARE(outcome.exitCode(), 1);
    QVERIFY(f.desktop.pasted.isEmpty());
    QVERIFY(f.clipboardIs(previousClipboard));
    const HistoryEntry entry = f.entry(outcome.historyId);
    QCOMPARE(entry.status, EntryStatus::Cancelled);
    QCOMPARE(entry.stage, EntryStage::Generation);
    QVERIFY(entry.result.isEmpty());
    QVERIFY(!entry.delivery);
    QCOMPARE(f.lastBody(), QString("Cancelled"));
    verifyCleanEnd(f);
}

void RunnerTests::cancelBeforeTheCaptureWritesNoEntry() {
    Fixture f;
    f.token.cancel();

    const RunOutcome outcome = f.run();

    QCOMPARE(outcome.kind, RunOutcome::Kind::Cancelled);
    QVERIFY(outcome.historyId.isEmpty());
    QVERIFY(f.desktopUntouched());
    QVERIFY(f.model.requests.isEmpty());
    QVERIFY(f.history.list().isEmpty());
    QCOMPARE(f.lastBody(), QString("Cancelled"));
    verifyCleanEnd(f);
}

void RunnerTests::cancelDuringDeliveryKeepsTheResultAndRestoresTheClipboard() {
    Fixture f;
    // The first Copy is the capture; the second, after the request, is the
    // verification copy of delivery.
    f.desktop.onEvent = [&](const QString &line) {
        if (line == QString("press Copy") && !f.model.requests.isEmpty())
            f.token.cancel();
    };

    const RunOutcome outcome = f.run();

    QCOMPARE(outcome.kind, RunOutcome::Kind::Cancelled);
    QVERIFY(f.desktop.pasted.isEmpty());
    QCOMPARE(f.desktop.presses(Key::Paste), 0);
    QVERIFY(f.clipboardIs(previousClipboard));
    const HistoryEntry entry = f.entry(outcome.historyId);
    QCOMPARE(entry.status, EntryStatus::Cancelled);
    QCOMPARE(entry.stage, EntryStage::Delivery);
    QCOMPARE(entry.result, answerText);
    QVERIFY(!entry.delivery);
    QCOMPARE(f.lastBody(), QString("Cancelled"));
    verifyCleanEnd(f);
}

void RunnerTests::failedModelOffersRetryAndRetryOnlyFillsTheClipboard() {
    Fixture f;
    f.model.answer = GenerateResult{GenerateResult::Kind::Failed, {}, {},
                                    Error{ErrorCode::Http, "HTTP 503: The model is overloaded.", "503"}};

    const RunOutcome failed = f.run();

    QCOMPARE(failed.kind, RunOutcome::Kind::Failed);
    QCOMPARE(failed.error->code, ErrorCode::Http);
    QVERIFY(f.desktop.pasted.isEmpty());
    QVERIFY(f.clipboardIs(previousClipboard));
    const HistoryEntry original = f.entry(failed.historyId);
    QCOMPARE(original.status, EntryStatus::Failed);
    QCOMPARE(original.stage, EntryStage::Generation);
    QCOMPARE(original.errorMessage, QString("HTTP 503: The model is overloaded."));
    QCOMPARE(f.lastBody(), QString("HTTP 503: The model is overloaded."));
    const std::optional<QStringList> command = retryCommand(f.lastNotice());
    QVERIFY(command);
    QCOMPARE(command->last(), failed.historyId);
    verifyCleanEnd(f);

    f.model.answer = GenerateResult{GenerateResult::Kind::Success, answerText, "STOP", {}};
    const RunOutcome repeated = f.retry(failed.historyId);

    QCOMPARE(repeated.kind, RunOutcome::Kind::Copied);
    QCOMPARE(repeated.reason, DeliveryReason::CopyOnly);
    QVERIFY(repeated.historyId != failed.historyId);
    QVERIFY(f.desktop.pasted.isEmpty());
    QCOMPARE(f.desktop.presses(Key::Paste), 0);
    QVERIFY(f.clipboardIs(answerText.toUtf8()));
    QCOMPARE(f.model.requests.size(), 2);
    QCOMPARE(f.model.requests[1].prompt, f.model.requests[0].prompt);
    const HistoryEntry retried = f.entry(repeated.historyId);
    QCOMPARE(retried.retryOf, failed.historyId);
    QCOMPARE(retried.status, EntryStatus::Succeeded);
    QCOMPARE(retried.delivery, std::optional<DeliveryOutcome>(DeliveryOutcome::Copied));
    QCOMPARE(retried.sourceText, original.sourceText);
    QCOMPARE(retried.prompt, original.prompt);
    QCOMPARE(retried.result, answerText);
    QCOMPARE(retried.windowClass, original.windowClass);
    QCOMPARE(retried.windowTitle, original.windowTitle);
    QCOMPARE(retried.action.promptTemplate, fixTemplate);
    QVERIFY(f.lastBody().contains("A retry only fills the clipboard."));
    verifyCleanEnd(f, 2);
}

void RunnerTests::incompleteAnswerIsKeptInHistoryAndNotDelivered() {
    Fixture f;
    f.model.answer = GenerateResult{GenerateResult::Kind::Incomplete, "the selected te", "MAX_TOKENS", {}};

    const RunOutcome outcome = f.run();

    QCOMPARE(outcome.kind, RunOutcome::Kind::Incomplete);
    QCOMPARE(outcome.exitCode(), 1);
    QCOMPARE(outcome.error->code, ErrorCode::Incomplete);
    QVERIFY(f.desktop.pasted.isEmpty());
    QVERIFY(f.clipboardIs(previousClipboard));
    const HistoryEntry entry = f.entry(outcome.historyId);
    QCOMPARE(entry.status, EntryStatus::Failed);
    QCOMPARE(entry.stage, EntryStage::Generation);
    QCOMPARE(entry.result, QString("the selected te"));
    QVERIFY(!entry.delivery);
    QVERIFY(!entry.errorMessage.isEmpty());
    QCOMPARE(f.lastBody(), QString("The answer is incomplete — it is in history"));
    verifyCleanEnd(f);
}

void RunnerTests::historyWriteFailuresStopBeforeSendingOrPasting() {
    for (const int failing : {1, 2, 3}) {
        Fixture f;
        f.history.failSaveNumber = failing;

        const RunOutcome outcome = f.run();

        QCOMPARE(outcome.kind, RunOutcome::Kind::Failed);
        QCOMPARE(outcome.error->code, ErrorCode::HistoryWrite);
        QVERIFY(f.desktop.pasted.isEmpty());
        QCOMPARE(f.desktop.presses(Key::Paste), 0);
        if (failing < 3) {
            QVERIFY(f.model.requests.isEmpty());
            QVERIFY(f.clipboardIs(previousClipboard));
            QCOMPARE(outcome.error->message, QString("The history entry could not be written."));
        } else {
            QCOMPARE(f.model.requests.size(), 1);
            QVERIFY(f.clipboardIs(answerText.toUtf8()));
            QCOMPARE(outcome.error->message,
                     QString("The result could not be saved to history. It is on the clipboard."));
        }
        if (failing == 1) {
            QVERIFY(outcome.historyId.isEmpty());
            QVERIFY(f.history.list().isEmpty());
        }
        QCOMPARE(f.lastBody(), outcome.error->message);
        verifyCleanEnd(f);
    }
}

void RunnerTests::missingKeyOrKeyringErrorStopsBeforeTheDesktopChanges() {
    {
        Fixture f;
        f.secrets.value = SecretLookup{};

        const RunOutcome outcome = f.run();

        QCOMPARE(outcome.kind, RunOutcome::Kind::Failed);
        QCOMPARE(outcome.error->code, ErrorCode::NoKey);
        QCOMPARE(outcome.error->message, QString("No Gemini API key is set. Run fixer key set."));
        QVERIFY(f.desktopUntouched());
        QVERIFY(f.model.requests.isEmpty());
        QVERIFY(f.history.list().isEmpty());
        QCOMPARE(f.lastBody(), outcome.error->message);
        QVERIFY(!retryCommand(f.lastNotice()));
        verifyCleanEnd(f);
    }
    {
        Fixture f;
        const Error keyring{ErrorCode::Keyring,
                            "Fixer could not read the Gemini API key from the keyring: the keyring is locked.",
                            "locked"};
        f.secrets.value = SecretLookup{SecretLookup::Source::None, {}, keyring};

        const RunOutcome outcome = f.run();

        QCOMPARE(outcome.kind, RunOutcome::Kind::Failed);
        QCOMPARE(outcome.error->code, ErrorCode::Keyring);
        QCOMPARE(outcome.error->message, keyring.message);
        QVERIFY(f.desktopUntouched());
        QVERIFY(f.model.requests.isEmpty());
        QVERIFY(f.history.list().isEmpty());
        verifyCleanEnd(f);
    }
}

void RunnerTests::invalidModelIdStopsTheRun() {
    Fixture f;
    f.config.defaultModel = "models/../secret";

    const RunOutcome outcome = f.run();

    QCOMPARE(outcome.kind, RunOutcome::Kind::Failed);
    QCOMPARE(outcome.error->code, ErrorCode::InvalidModel);
    QCOMPARE(outcome.error->message, QString("Invalid model id: \"models/../secret\"."));
    QVERIFY(f.desktopUntouched());
    QVERIFY(f.model.requests.isEmpty());
    verifyCleanEnd(f);
}

void RunnerTests::unsupportedDesktopNeverAsksForTheLock() {
    Fixture f;
    f.desktop.unavailable = Error{ErrorCode::Unsupported, "Fixer needs a Hyprland session.", {}};
    // Were the lock asked, the run would end Busy instead.
    f.lock.next = RunLock::Attempt{RunLock::State::Busy, RunInfo{1, "Other", {}}, {}};

    const RunOutcome outcome = f.run();

    QCOMPARE(outcome.kind, RunOutcome::Kind::Failed);
    QCOMPARE(outcome.error->code, ErrorCode::Unsupported);
    QCOMPARE(outcome.error->message, QString("Fixer needs a Hyprland session."));
    QVERIFY(f.notifier.shown.isEmpty());
    QVERIFY(f.desktopUntouched());
    QCOMPARE(f.secrets.lookups, 0);
    QCOMPARE(f.lock.releases, 0);
    QVERIFY(f.lock.describedAction.isEmpty());

    const RunOutcome retried = f.retry({});
    QCOMPARE(retried.kind, RunOutcome::Kind::Failed);
    QCOMPARE(retried.error->code, ErrorCode::Unsupported);
    QVERIFY(f.notifier.shown.isEmpty());
}

void RunnerTests::missingActiveWindowStopsBeforeTheKeyring() {
    Fixture f;
    f.desktop.failActiveWindow = true;

    const RunOutcome outcome = f.run();

    QCOMPARE(outcome.kind, RunOutcome::Kind::Failed);
    QCOMPARE(outcome.error->code, ErrorCode::NoActiveWindow);
    QCOMPARE(f.secrets.lookups, 0);
    QVERIFY(f.desktopUntouched());
    QVERIFY(f.history.list().isEmpty());
    verifyCleanEnd(f);
}

void RunnerTests::unusableActionsStopWithTheirErrors() {
    struct Case {
        QString name;
        ErrorCode code;
        QString headline;
    };
    const QList<Case> cases{
        {"missing-action", ErrorCode::ActionNotFound, "missing-action"},
        {"off", ErrorCode::ActionDisabled, "Switched off"},
        {"dictate", ErrorCode::VoiceUnsupported, "Dictate"},
        {"broken", ErrorCode::ActionInvalid, "broken"},
    };
    for (const Case &c : cases) {
        Fixture f;
        QVERIFY(f.addAction("off", "Switched off", "Fix {text}", OutputMode::Replace, false));
        QVERIFY(f.addAction("dictate", "Dictate", "Write down: {voice}"));
        QVERIFY(f.addRawActionFile("broken", "---\noutput: sideways\n---\nFix {text}\n"));

        const RunOutcome outcome = f.run(c.name);

        QCOMPARE(outcome.kind, RunOutcome::Kind::Failed);
        QCOMPARE(outcome.error->code, c.code);
        QCOMPARE(f.lastNotice().headline, c.headline);
        QCOMPARE(f.lastBody(), f.messages.describe(*outcome.error));
        QVERIFY(!retryCommand(f.lastNotice()));
        QVERIFY(f.desktopUntouched());
        QCOMPARE(f.secrets.lookups, 0);
        QVERIFY(f.model.requests.isEmpty());
        QVERIFY(f.history.list().isEmpty());
        verifyCleanEnd(f);
    }
    Fixture f;
    QVERIFY(f.addAction("off", "Switched off", "Fix {text}", OutputMode::Replace, false));
    QCOMPARE(f.run("off").error->message, QString("The action \"off\" is switched off."));
    QVERIFY(f.addAction("dictate", "Dictate", "Write down: {voice}"));
    QCOMPARE(f.run("dictate").error->message,
             QString("The action \"dictate\" uses {voice}, which this version does not support."));
}

void RunnerTests::keyRejectedAtCaptureIsStoredWithoutRetry() {
    Fixture f;
    f.desktop.rejectKeys = hyprlandAnswer;

    const RunOutcome outcome = f.run();

    QCOMPARE(outcome.kind, RunOutcome::Kind::Failed);
    QCOMPARE(outcome.error->code, ErrorCode::KeyRejected);
    QCOMPARE(outcome.error->message, "Hyprland did not accept the key: " + hyprlandAnswer + ".");
    QCOMPARE(outcome.error->detail, hyprlandAnswer);
    QVERIFY(f.model.requests.isEmpty());
    QVERIFY(f.desktop.pasted.isEmpty());
    QVERIFY(f.clipboardIs(previousClipboard));

    const HistoryEntry entry = f.entry(outcome.historyId);
    QCOMPARE(entry.id, outcome.historyId);
    QCOMPARE(entry.stage, EntryStage::Capture);
    QCOMPARE(entry.status, EntryStatus::Failed);
    QVERIFY(entry.errorMessage.contains(hyprlandAnswer));
    QVERIFY(entry.sourceText.isEmpty());
    QVERIFY(entry.prompt.isEmpty());
    QCOMPARE(entry.windowClass, QString("chromium"));

    QVERIFY(f.lastBody().contains(hyprlandAnswer));
    QVERIFY(!retryCommand(f.lastNotice()));
    verifyCleanEnd(f);

    const RunOutcome repeated = f.retry(outcome.historyId);
    QCOMPARE(repeated.kind, RunOutcome::Kind::Failed);
    QCOMPARE(repeated.error->code, ErrorCode::Usage);
    QCOMPARE(repeated.error->message, QString("That operation has no text to repeat."));
    QVERIFY(f.model.requests.isEmpty());
    QCOMPARE(f.history.list().size(), 1);
    verifyCleanEnd(f, 2);
}

void RunnerTests::keyRejectedAtPasteLeavesTheResultCopied() {
    Fixture f;
    // Hyprland starts refusing keys after the verification copy went through.
    f.desktop.onEvent = [&](const QString &line) {
        if (line == QString("release Copy") && !f.model.requests.isEmpty())
            f.desktop.rejectKeys = hyprlandAnswer;
    };

    const RunOutcome outcome = f.run();

    QCOMPARE(outcome.kind, RunOutcome::Kind::Copied);
    QCOMPARE(outcome.reason, DeliveryReason::KeyRejected);
    QCOMPARE(outcome.detail, hyprlandAnswer);
    QVERIFY(f.desktop.pasted.isEmpty());
    QVERIFY(f.clipboardIs(answerText.toUtf8()));
    const HistoryEntry entry = f.entry(outcome.historyId);
    QCOMPARE(entry.status, EntryStatus::Succeeded);
    QCOMPARE(entry.delivery, std::optional<DeliveryOutcome>(DeliveryOutcome::Copied));
    QCOMPARE(entry.errorMessage, "Hyprland did not accept the key: " + hyprlandAnswer + ".");
    QVERIFY(f.lastBody().contains(hyprlandAnswer));
    verifyCleanEnd(f);
}

void RunnerTests::captureFailuresStopWithTheirErrors() {
    {
        Fixture f;
        f.desktop.failClipboardReads = true;
        const RunOutcome outcome = f.run();
        QCOMPARE(outcome.kind, RunOutcome::Kind::Failed);
        QCOMPARE(outcome.error->code, ErrorCode::Clipboard);
        QCOMPARE(outcome.error->message, QString("The clipboard could not be used."));
        QVERIFY(!outcome.error->detail.isEmpty());
        QVERIFY(f.model.requests.isEmpty());
        QVERIFY(f.history.list().isEmpty());
        verifyCleanEnd(f);
    }
    {
        Fixture f;
        f.desktop.onEvent = [&](const QString &line) {
            if (line == QString("release Copy"))
                f.desktop.window.address = "0x55e400003000";
        };
        const RunOutcome outcome = f.run();
        QCOMPARE(outcome.kind, RunOutcome::Kind::Failed);
        QCOMPARE(outcome.error->code, ErrorCode::WindowChanged);
        QCOMPARE(outcome.error->message, QString("The window changed before the selection could be read."));
        QVERIFY(f.clipboardIs(previousClipboard));
        QVERIFY(f.model.requests.isEmpty());
        verifyCleanEnd(f);
    }
    {
        Fixture f;
        f.config.strictSelection = true;
        f.desktop.primary = QByteArray("a different primary selection");
        const RunOutcome outcome = f.run();
        QCOMPARE(outcome.kind, RunOutcome::Kind::Failed);
        QCOMPARE(outcome.error->code, ErrorCode::StrictMismatch);
        QCOMPARE(outcome.error->message, QString("The copied text does not match the selection."));
        QVERIFY(f.model.requests.isEmpty());
        verifyCleanEnd(f);
    }
}

void RunnerTests::clipboardThatCannotBeWrittenLeavesTheResultInHistory() {
    Fixture f;
    f.model.onRequest = [&] { f.desktop.failClipboardWrites = true; };

    const RunOutcome outcome = f.run();

    QCOMPARE(outcome.kind, RunOutcome::Kind::HistoryOnly);
    QCOMPARE(outcome.exitCode(), 1);
    QCOMPARE(outcome.error->code, ErrorCode::Clipboard);
    QCOMPARE(outcome.error->message, QString("The clipboard could not be written. The result is in history."));
    QVERIFY(f.desktop.pasted.isEmpty());
    const HistoryEntry entry = f.entry(outcome.historyId);
    QCOMPARE(entry.status, EntryStatus::Succeeded);
    QCOMPARE(entry.delivery, std::optional<DeliveryOutcome>(DeliveryOutcome::HistoryOnly));
    QCOMPARE(entry.result, answerText);
    QCOMPARE(f.lastBody(), outcome.error->message);
    const std::optional<QStringList> command = retryCommand(f.lastNotice());
    QVERIFY(command);
    QCOMPARE(command->last(), outcome.historyId);
    verifyCleanEnd(f);
}

void RunnerTests::staleRunIsMarkedInterrupted() {
    Fixture f;
    const HistoryEntry stale = f.storeEntry(EntryStatus::Running, EntryStage::Generation);
    f.lock.stale = RunInfo{999999, fixName, stale.id};
    f.clock.advance(1000);

    const RunOutcome outcome = f.run();

    QCOMPARE(outcome.kind, RunOutcome::Kind::PasteSent);
    QCOMPARE(f.entry(stale.id).status, EntryStatus::Interrupted);
    QCOMPARE(f.entry(outcome.historyId).status, EntryStatus::Succeeded);
    QVERIFY(!f.lock.stale);
    verifyCleanEnd(f);
}

void RunnerTests::noticesNeverShowTheUsersText() {
    const QByteArray secretSource("SECRET-SOURCE-7731 my private words");
    const QString secretAnswer("SECRET-ANSWER-4410 the private reply");
    const QString secretTitle("SECRET-TITLE-9921 Inbox");
    for (int scenario = 0; scenario < 3; ++scenario) {
        Fixture f;
        f.desktop.selection = secretSource;
        f.desktop.window.title = secretTitle;
        f.model.answer.text = secretAnswer;
        if (scenario == 1)
            f.model.onRequest = [&] { f.desktop.window.address = "0x55e400002000"; };
        if (scenario == 2)
            f.model.answer.kind = GenerateResult::Kind::Incomplete;

        const RunOutcome outcome = f.run();
        QVERIFY(outcome.historyId.size() > 0);

        const QString shown = f.notifier.allText() + f.disclosure.allText();
        QVERIFY(!shown.isEmpty());
        QVERIFY(!shown.contains("SECRET-"));
        QVERIFY(!f.lock.describedAction.contains("SECRET-"));
        QCOMPARE(f.entry(outcome.historyId).windowTitle, secretTitle);
        verifyCleanEnd(f);
    }
}

void RunnerTests::bytesSurviveTheRoundTrip() {
    Fixture f;
    QVERIFY(f.addAction("continue", "Continue", "Continue: {text}", OutputMode::Append));
    const QByteArray source("Привет, мир 👋\nвторая строка\r\n\tконец  ");
    const QString answer = QString::fromUtf8("Ответ готов 🎉\nи ещё строка");
    f.desktop.selection = source;
    f.model.answer.text = answer;

    const RunOutcome outcome = f.run("continue");

    QCOMPARE(outcome.kind, RunOutcome::Kind::PasteSent);
    QCOMPARE(f.model.requests[0].prompt, "Continue: " + QString::fromUtf8(source));
    const QByteArray expected = source + "\n" + answer.toUtf8();
    QCOMPARE(f.desktop.pasted, QList<QByteArray>{expected});
    const HistoryEntry entry = f.entry(outcome.historyId);
    QCOMPARE(entry.sourceText.toUtf8(), source);
    QCOMPARE(entry.result.toUtf8(), expected);
    verifyCleanEnd(f);
}

void RunnerTests::disclosureIsShownOnceAndOnlyWithANotifier() {
    {
        Fixture f;
        QVERIFY(!QFileInfo::exists(f.home.paths.disclosedFile));

        QCOMPARE(f.run().kind, RunOutcome::Kind::PasteSent);
        QCOMPARE(f.disclosure.shown.size(), 1);
        QCOMPARE(f.disclosure.shown[0].body, f.messages.disclosure().body);
        QVERIFY(f.disclosure.flushes >= 1);
        QVERIFY(QFileInfo::exists(f.home.paths.disclosedFile));
        QVERIFY(!f.notifier.allText().contains(f.messages.disclosure().body));

        f.desktop.selection = selectedText;
        QCOMPARE(f.run().kind, RunOutcome::Kind::PasteSent);
        QCOMPARE(f.disclosure.shown.size(), 1);
        verifyCleanEnd(f, 2);
    }
    {
        Fixture f;
        f.withDisclosure = false;

        QCOMPARE(f.run().kind, RunOutcome::Kind::PasteSent);
        QVERIFY(f.disclosure.shown.isEmpty());
        QVERIFY(!QFileInfo::exists(f.home.paths.disclosedFile));
        verifyCleanEnd(f);
    }
}

void RunnerTests::selectionOverTheLimitIsRefused() {
    Fixture f;
    f.config.maxInputChars = 5;

    const RunOutcome outcome = f.run();

    QCOMPARE(outcome.kind, RunOutcome::Kind::Failed);
    QCOMPARE(outcome.error->code, ErrorCode::InputTooLong);
    QCOMPARE(outcome.error->message, QString("The selection is longer than 5 characters."));
    QVERIFY(f.model.requests.isEmpty());
    QVERIFY(f.history.list().isEmpty());
    QVERIFY(f.clipboardIs(previousClipboard));
    QCOMPARE(f.lastBody(), outcome.error->message);
    verifyCleanEnd(f);
}

void RunnerTests::expiredHistoryIsDeletedAtTheEnd() {
    Fixture f;
    f.config.retentionDays = 7;
    const HistoryEntry old = f.storeEntry(EntryStatus::Succeeded, EntryStage::Delivery);
    QVERIFY(f.history.load(old.id).ok());
    f.clock.jumpDays(10);

    const RunOutcome outcome = f.run();

    QCOMPARE(outcome.kind, RunOutcome::Kind::PasteSent);
    QVERIFY(!f.history.load(old.id).ok());
    QVERIFY(f.history.load(outcome.historyId).ok());
    verifyCleanEnd(f);
}

void RunnerTests::expiredHistoryIsKeptWhileTheRetentionIsInDoubt() {
    // config.json holds "retention_day": 0. The default of thirty days is in
    // effect, and it is not what its owner meant: nothing is deleted.
    Fixture f;
    f.config.retentionLookalike = "retention_day";
    const HistoryEntry old = f.storeEntry(EntryStatus::Succeeded, EntryStage::Delivery);
    f.clock.jumpDays(400);

    const RunOutcome outcome = f.run();

    QCOMPARE(outcome.kind, RunOutcome::Kind::PasteSent);
    QVERIFY(f.history.load(old.id).ok());
    QVERIFY(f.history.load(outcome.historyId).ok());
    verifyCleanEnd(f);

    // Corrected, the next run cleans up.
    f.config.retentionLookalike.clear();
    f.desktop.selection = QByteArray("second selection");
    const RunOutcome next = f.run();
    QCOMPARE(next.kind, RunOutcome::Kind::PasteSent);
    QVERIFY(!f.history.load(old.id).ok());
}

void RunnerTests::expiredHistoryIsKeptWhenTheSettingsFileShowedUpDuringTheRun() {
    // The run read its settings in the moment an editor had moved the old
    // config.json away to write the new one: it got the defaults. By the end
    // of the run the file is back, and its retention is not the one the run
    // knows.
    Fixture f;
    f.config.fileMissing = true;
    const HistoryEntry old = f.storeEntry(EntryStatus::Succeeded, EntryStage::Delivery);
    f.clock.jumpDays(400);
    QVERIFY(QDir().mkpath(f.home.paths.configDir));
    QFile settings(f.home.paths.configFile);
    QVERIFY(settings.open(QIODevice::WriteOnly));
    settings.write("{\"retention_days\": 0}");
    settings.close();
    // The folder has been quiet for years: only the file itself says no.
    struct timespec times[2];
    times[0].tv_sec = times[1].tv_sec = 1577836800;
    times[0].tv_nsec = times[1].tv_nsec = 0;
    QCOMPARE(::utimensat(AT_FDCWD, QFile::encodeName(f.home.paths.configDir).constData(), times, 0), 0);

    const RunOutcome outcome = f.run();

    QCOMPARE(outcome.kind, RunOutcome::Kind::PasteSent);
    QVERIFY(f.history.load(old.id).ok());
    verifyCleanEnd(f);
}

void RunnerTests::expiredHistoryIsKeptWhenTheRetentionWasChangedDuringTheRun() {
    // The run read thirty days. While it waited for the model its owner
    // saved "keep for ever": the run must not delete by what it read.
    Fixture f;
    const HistoryEntry old = f.storeEntry(EntryStatus::Succeeded, EntryStage::Delivery);
    f.clock.jumpDays(400);
    QVERIFY(QDir().mkpath(f.home.paths.configDir));
    QFile settings(f.home.paths.configFile);
    QVERIFY(settings.open(QIODevice::WriteOnly));
    settings.write("{\"retention_days\": 0}");
    settings.close();

    const RunOutcome outcome = f.run();

    QCOMPARE(outcome.kind, RunOutcome::Kind::PasteSent);
    QVERIFY(f.history.load(old.id).ok());
    verifyCleanEnd(f);

    // Once the file says what the run read, the next run cleans up.
    QVERIFY(settings.open(QIODevice::WriteOnly | QIODevice::Truncate));
    settings.write("{\"retention_days\": 30}");
    settings.close();
    f.desktop.selection = QByteArray("second selection");
    const RunOutcome next = f.run();
    QCOMPARE(next.kind, RunOutcome::Kind::PasteSent);
    QVERIFY(!f.history.load(old.id).ok());
}

void RunnerTests::retryRepeatsTheNewestEntryAndRespectsTheLock() {
    Fixture f;
    const RunOutcome first = f.run();
    QCOMPARE(first.kind, RunOutcome::Kind::PasteSent);
    f.desktop.selection = QByteArray("second selection");
    const RunOutcome second = f.run();
    QCOMPARE(second.kind, RunOutcome::Kind::PasteSent);

    const RunOutcome repeated = f.retry({});

    QCOMPARE(repeated.kind, RunOutcome::Kind::Copied);
    QCOMPARE(repeated.reason, DeliveryReason::CopyOnly);
    QCOMPARE(f.entry(repeated.historyId).retryOf, second.historyId);
    QCOMPARE(f.model.requests.last().prompt, QString("Fix grammar: second selection"));
    QCOMPARE(f.desktop.pasted.size(), 2);
    verifyCleanEnd(f, 3);

    f.lock.next = RunLock::Attempt{RunLock::State::Busy, RunInfo{77, "Translate", {}}, {}};
    const qsizetype requestsBefore = f.model.requests.size();
    const RunOutcome busy = f.retry(first.historyId);
    QCOMPARE(busy.kind, RunOutcome::Kind::Busy);
    QCOMPARE(f.model.requests.size(), requestsBefore);
    QCOMPARE(f.lastBody(), QString("Busy: Translate"));
    QCOMPARE(f.lock.releases, 3);

    Fixture empty;
    const RunOutcome unknown = empty.retry("does-not-exist");
    QCOMPARE(unknown.kind, RunOutcome::Kind::Failed);
    QCOMPARE(unknown.error->code, ErrorCode::HistoryRead);
    QCOMPARE(unknown.error->message, QString("There is no history entry does-not-exist."));
    QVERIFY(empty.model.requests.isEmpty());
    QVERIFY(empty.desktopUntouched());
    verifyCleanEnd(empty);

    const RunOutcome nothing = empty.retry({});
    QCOMPARE(nothing.kind, RunOutcome::Kind::Failed);
    QCOMPARE(nothing.error->code, ErrorCode::HistoryRead);
}

void RunnerTests::outcomeJsonHasTheDocumentedKeys() {
    const QStringList keys{"action", "detail", "error", "historyId", "outcome", "reason"};
    {
        Fixture f;
        const RunOutcome pasted = f.run();
        const QJsonObject json = pasted.toJson();
        QCOMPARE(json.keys(), keys);
        QCOMPARE(json.value("outcome").toString(), QString("pasteSent"));
        QCOMPARE(json.value("action").toString(), QString("fix"));
        QCOMPARE(json.value("historyId").toString(), pasted.historyId);
        QVERIFY(json.value("reason").isNull());
        QVERIFY(json.value("detail").isNull());
        QVERIFY(json.value("error").isNull());
    }
    {
        Fixture f;
        f.model.onRequest = [&] { f.desktop.window.address = "0x55e400002000"; };
        const QJsonObject json = f.run().toJson();
        QCOMPARE(json.keys(), keys);
        QCOMPARE(json.value("outcome").toString(), QString("copied"));
        QCOMPARE(json.value("reason").toString(), QString("windowChanged"));
        QVERIFY(json.value("historyId").isString());
        QVERIFY(json.value("detail").isNull());
        QVERIFY(json.value("error").isNull());
    }
    {
        RunOutcome rejected;
        rejected.kind = RunOutcome::Kind::Copied;
        rejected.actionFile = "fix";
        rejected.reason = DeliveryReason::KeyRejected;
        rejected.detail = hyprlandAnswer;
        const QJsonObject json = rejected.toJson();
        QCOMPARE(json.value("reason").toString(), QString("keyRejected"));
        QCOMPARE(json.value("detail").toString(), hyprlandAnswer);
        QVERIFY(json.value("historyId").isNull());
    }
    {
        Fixture f;
        f.secrets.value = SecretLookup{};
        const QJsonObject json = f.run().toJson();
        QCOMPARE(json.keys(), keys);
        QCOMPARE(json.value("outcome").toString(), QString("failed"));
        QVERIFY(json.value("historyId").isNull());
        QVERIFY(json.value("reason").isNull());
        const QJsonObject error = json.value("error").toObject();
        QCOMPARE(error.keys(), (QStringList{"code", "message"}));
        QCOMPARE(error.value("code").toString(), QString("noKey"));
        QCOMPARE(error.value("message").toString(), QString("No Gemini API key is set. Run fixer key set."));
    }
}

void RunnerTests::outcomeNamesAndExitCodes() {
    const QList<QPair<RunOutcome::Kind, QString>> kinds{
        {RunOutcome::Kind::PasteSent, "pasteSent"},     {RunOutcome::Kind::Copied, "copied"},
        {RunOutcome::Kind::HistoryOnly, "historyOnly"}, {RunOutcome::Kind::NoSelection, "noSelection"},
        {RunOutcome::Kind::Busy, "busy"},               {RunOutcome::Kind::Cancelled, "cancelled"},
        {RunOutcome::Kind::Incomplete, "incomplete"},   {RunOutcome::Kind::Failed, "failed"},
    };
    for (const auto &[kind, name] : kinds) {
        QCOMPARE(runOutcomeName(kind), name);
        RunOutcome outcome;
        outcome.kind = kind;
        const bool delivered = kind == RunOutcome::Kind::PasteSent || kind == RunOutcome::Kind::Copied;
        QCOMPARE(outcome.exitCode(), delivered ? 0 : 1);
    }
    const QList<QPair<DeliveryReason, QString>> reasons{
        {DeliveryReason::None, ""},
        {DeliveryReason::CopyOnly, "copyOnly"},
        {DeliveryReason::WindowChanged, "windowChanged"},
        {DeliveryReason::Terminal, "terminal"},
        {DeliveryReason::SelectionChanged, "selectionChanged"},
        {DeliveryReason::SelectionGone, "selectionGone"},
        {DeliveryReason::KeyRejected, "keyRejected"},
        {DeliveryReason::PasteUnconfirmed, "pasteUnconfirmed"},
        {DeliveryReason::ClipboardError, "clipboardError"},
        {DeliveryReason::Cancelled, "cancelled"},
    };
    for (const auto &[reason, name] : reasons)
        QCOMPARE(deliveryReasonName(reason), name);
}

void RunnerTests::disclosureThatWasNotHandedOverIsShownAgain() {
    Fixture f;
    // The notification program failed, so the note does not count as shown.
    f.disclosure.delivered = false;
    QCOMPARE(f.run().kind, RunOutcome::Kind::PasteSent);
    QCOMPARE(f.disclosure.shown.size(), 1);
    QVERIFY(!QFileInfo::exists(f.home.paths.disclosedFile));

    // The next request shows it again, and this time it is taken.
    f.disclosure.delivered = true;
    f.desktop.selection = selectedText;
    QCOMPARE(f.run().kind, RunOutcome::Kind::PasteSent);
    QCOMPARE(f.disclosure.shown.size(), 2);
    QVERIFY(QFileInfo::exists(f.home.paths.disclosedFile));

    f.desktop.selection = selectedText;
    QCOMPARE(f.run().kind, RunOutcome::Kind::PasteSent);
    QCOMPARE(f.disclosure.shown.size(), 2);
}

void RunnerTests::missingToolIsShownAsANotificationWithoutTheLock() {
    const Error missing{ErrorCode::MissingTool, "Fixer cannot work in this Hyprland session. Not installed: wl-copy.",
                        {}};
    Fixture f;
    f.desktop.unavailable = missing;
    // Were the lock asked, the run would end Busy instead.
    f.lock.next = RunLock::Attempt{RunLock::State::Busy, RunInfo{1, "Other", {}}, {}};

    const RunOutcome outcome = f.run();

    QCOMPARE(outcome.kind, RunOutcome::Kind::Failed);
    QCOMPARE(outcome.error->code, ErrorCode::MissingTool);
    // A hotkey has no terminal: the notice is how the user learns what to install.
    QCOMPARE(f.notifier.shown.size(), 1);
    QCOMPARE(f.lastNotice().headline, QString("fix"));
    QCOMPARE(f.lastBody(), missing.message);
    QVERIFY(!retryCommand(f.lastNotice()));
    QVERIFY(f.notifier.flushes >= 1);
    QVERIFY(f.desktopUntouched());
    QCOMPARE(f.secrets.lookups, 0);
    QCOMPARE(f.lock.releases, 0);
    QVERIFY(f.history.list().isEmpty());

    // A retry says it under Fixer's own name.
    Fixture again;
    again.desktop.unavailable = missing;
    QCOMPARE(again.retry({}).kind, RunOutcome::Kind::Failed);
    QCOMPARE(again.notifier.shown.size(), 1);
    QCOMPARE(again.lastNotice().headline, QString("Fixer"));
    QCOMPARE(again.lastBody(), missing.message);
}

void RunnerTests::voiceIsNamedBeforeSwitchedOff() {
    // An action imported from the Mac arrives switched off because of
    // {voice}; "switched off" alone would not say why it cannot run.
    Fixture f;
    QVERIFY(f.addAction("note", "Voice note", "Clean up: {voice}", OutputMode::Append, false));

    const RunOutcome outcome = f.run("note");

    QCOMPARE(outcome.kind, RunOutcome::Kind::Failed);
    QCOMPARE(outcome.error->code, ErrorCode::VoiceUnsupported);
    QVERIFY(f.desktopUntouched());
}

void RunnerTests::lateCopyAfterNoSelectionDoesNotReplaceTheClipboard() {
    // The window answers Copy 100 ms after its time ran out. By then the run
    // has said "No text selected" and put the clipboard back; the late copy
    // must not take its place.
    Fixture f;
    f.desktop.copyDelayMs = f.config.captureTimeoutMs + 100;

    const RunOutcome outcome = f.run();
    // Whatever the window still had to say has been said by now.
    f.clock.advance(2000);

    QCOMPARE(outcome.kind, RunOutcome::Kind::NoSelection);
    QCOMPARE(f.lastBody(), QString("No text selected"));
    QVERIFY(f.clipboardIs(previousClipboard));
    QCOMPARE(f.desktop.clipboardMark, ClipboardMark::Sensitive);
    QVERIFY(f.model.requests.isEmpty());
    QVERIFY(f.history.list().isEmpty());
    QVERIFY(f.desktop.held.isEmpty());
}

void RunnerTests::lateCopyAfterARejectedKeyDoesNotReplaceTheClipboard() {
    // The answer said Rejected, yet the window got the key and copies after
    // the run has reported the problem and put the clipboard back.
    Fixture f;
    f.desktop.rejectKeys = hyprlandAnswer;
    f.desktop.rejectedKeyGoesDown = true;
    f.desktop.copyDelayMs = 80;

    const RunOutcome outcome = f.run();
    f.clock.advance(2000);

    QCOMPARE(outcome.kind, RunOutcome::Kind::Failed);
    QCOMPARE(outcome.error->code, ErrorCode::KeyRejected);
    QVERIFY(f.clipboardIs(previousClipboard));
    QCOMPARE(f.desktop.clipboardMark, ClipboardMark::Sensitive);
    QVERIFY(f.model.requests.isEmpty());
    verifyCleanEnd(f);
}

void RunnerTests::lateCopyAfterACancelledCaptureDoesNotReplaceTheClipboard() {
    Fixture f;
    f.desktop.copyDelayMs = 100;
    f.clock.after(60, [&f] { f.token.cancel(); });

    const RunOutcome outcome = f.run();
    f.clock.advance(2000);

    QCOMPARE(outcome.kind, RunOutcome::Kind::Cancelled);
    QVERIFY(f.clipboardIs(previousClipboard));
    QVERIFY(f.model.requests.isEmpty());
    QVERIFY(f.history.list().isEmpty());
    verifyCleanEnd(f);
}

void RunnerTests::unconfirmedPasteIsStoredAndToldApart() {
    // The capture and the verification copy go through; only the Paste press
    // gets no answer from the compositor.
    Fixture f;
    int copyReleases = 0;
    f.desktop.onEvent = [&f, &copyReleases](const QString &line) {
        if (line == "release Copy" && ++copyReleases == 2)
            f.desktop.unconfirmedKeys = QString("hyprctl did not answer");
    };

    const RunOutcome outcome = f.run();

    QCOMPARE(outcome.kind, RunOutcome::Kind::Copied);
    QCOMPARE(outcome.reason, DeliveryReason::PasteUnconfirmed);
    QCOMPARE(outcome.detail, QString("hyprctl did not answer"));
    QCOMPARE(outcome.toJson().value("reason").toString(), QString("pasteUnconfirmed"));
    QCOMPARE(outcome.exitCode(), 0);
    // The user is told to look before pasting again, not simply to paste.
    QVERIFY2(f.lastBody().startsWith("The paste was not confirmed"), qPrintable(f.lastBody()));
    QVERIFY(!f.lastBody().startsWith("Done"));
    QCOMPARE(f.lastNotice().urgency, Notice::Urgency::Normal);
    QVERIFY(f.clipboardIs(answerText.toUtf8()));
    QCOMPARE(f.desktop.clipboardMark, ClipboardMark::Plain);
    QVERIFY(f.desktop.held.isEmpty());

    const HistoryEntry entry = f.entry(outcome.historyId);
    QCOMPARE(entry.status, EntryStatus::Succeeded);
    QVERIFY(entry.delivery.has_value());
    QCOMPARE(*entry.delivery, DeliveryOutcome::Copied);
    QCOMPARE(entry.errorMessage, QString("Hyprland did not confirm the paste: hyprctl did not answer."));
    QCOMPARE(entry.result, answerText);
    verifyCleanEnd(f);
}

void RunnerTests::disclosureIsNotWaitedForBeforeTheRequest() {
    // The note is started like every notice and settled when the run ends: a
    // notification service that hangs must not hold the request back.
    Fixture f;
    int flushesAtTheRequest = -1;
    f.model.onRequest = [&f, &flushesAtTheRequest] { flushesAtTheRequest = f.disclosure.flushes; };

    QCOMPARE(f.run().kind, RunOutcome::Kind::PasteSent);

    QCOMPARE(f.disclosure.shown.size(), 1);
    QCOMPARE(flushesAtTheRequest, 0);
    QVERIFY(f.disclosure.flushes >= 1);
    QVERIFY(QFileInfo::exists(f.home.paths.disclosedFile));
}

void RunnerTests::unconfirmedCaptureKeyGoesOnWithACopyAndStopsWithoutOne() {
    {
        // The answer to the capture's Copy is lost, the copy itself arrives:
        // the run goes on as if nothing had happened.
        Fixture f;
        f.desktop.unconfirmedKeys = QString("hyprctl did not answer");
        f.desktop.onEvent = [&f](const QString &line) {
            if (line == "press unconfirmed")
                f.desktop.unconfirmedKeys.reset();
        };

        const RunOutcome outcome = f.run();

        QCOMPARE(outcome.kind, RunOutcome::Kind::PasteSent);
        QCOMPARE(f.model.requests.size(), 1);
        QCOMPARE(f.desktop.pasted, QList<QByteArray>{answerText.toUtf8()});
        QVERIFY(f.clipboardIs(previousClipboard));
        verifyCleanEnd(f);
    }
    {
        // No answer and no copy: nobody knows whether the key was pressed,
        // and the run says exactly that.
        Fixture f;
        f.desktop.unconfirmedKeys = QString("hyprctl did not answer");
        f.desktop.unconfirmedKeyGoesDown = false;

        const RunOutcome outcome = f.run();
        f.clock.advance(2000);

        QCOMPARE(outcome.kind, RunOutcome::Kind::Failed);
        QCOMPARE(outcome.error->code, ErrorCode::KeyRejected);
        QCOMPARE(outcome.error->message, QString("Hyprland did not confirm the key: hyprctl did not answer."));
        QCOMPARE(f.lastBody(), outcome.error->message);
        QVERIFY(!retryCommand(f.lastNotice()));
        QVERIFY(f.model.requests.isEmpty());
        QVERIFY(f.clipboardIs(previousClipboard));
        const HistoryEntry entry = f.entry(outcome.historyId);
        QCOMPARE(entry.stage, EntryStage::Capture);
        QCOMPARE(entry.status, EntryStatus::Failed);
        QCOMPARE(entry.errorMessage, outcome.error->message);
        verifyCleanEnd(f);
    }
    {
        // The key did go down, in a window too slow to answer in time: the
        // copy that arrives afterwards is put right.
        Fixture f;
        f.desktop.unconfirmedKeys = QString("hyprctl did not answer");
        f.desktop.copyDelayMs = f.config.captureTimeoutMs + 100;

        const RunOutcome outcome = f.run();
        f.clock.advance(2000);

        QCOMPARE(outcome.kind, RunOutcome::Kind::Failed);
        QVERIFY(f.model.requests.isEmpty());
        QVERIFY(f.clipboardIs(previousClipboard));
        verifyCleanEnd(f);
    }
}

void RunnerTests::rejectedVerificationKeyLeavesTheResultGuardedAfterTheNotice() {
    // After the answer, the verification copy's key is answered with an
    // error, yet the window got it and copies 80 ms later.
    Fixture f;
    qint64 pressedAt = -1;
    qint64 toldAt = -1;
    f.model.onRequest = [&f] {
        f.desktop.rejectKeys = hyprlandAnswer;
        f.desktop.rejectedKeyGoesDown = true;
        f.desktop.copyDelayMs = 80;
    };
    f.desktop.onEvent = [&f, &pressedAt](const QString &line) {
        if (line == "press rejected" && pressedAt < 0)
            pressedAt = f.clock.elapsedMs();
    };
    f.notifier.onShow = [&f, &toldAt](const Notice &notice) {
        if (notice.body.startsWith("Done"))
            toldAt = f.clock.elapsedMs();
    };

    const RunOutcome outcome = f.run();
    f.clock.advance(2000);

    QCOMPARE(outcome.kind, RunOutcome::Kind::Copied);
    QCOMPARE(outcome.reason, DeliveryReason::KeyRejected);
    QCOMPARE(f.entry(outcome.historyId).errorMessage, "Hyprland did not accept the key: " + hyprlandAnswer + ".");
    QVERIFY(f.desktop.pasted.isEmpty());
    QCOMPARE(f.desktop.log.count("release Paste"), 0);
    // The late copy did not take the place of the result.
    QVERIFY(f.clipboardIs(answerText.toUtf8()));
    QCOMPARE(f.desktop.clipboardMark, ClipboardMark::Plain);
    // And the user was told before the wait for it began.
    QVERIFY(pressedAt >= 0);
    QVERIFY(toldAt >= 0);
    QVERIFY2(toldAt < pressedAt + 80, qPrintable(QString("%1 / %2").arg(toldAt).arg(pressedAt)));
    verifyCleanEnd(f);
}

void RunnerTests::unconfirmedVerificationKeyWithoutACopyIsToldApart() {
    Fixture f;
    f.model.onRequest = [&f] {
        f.desktop.unconfirmedKeys = QString("hyprctl did not answer");
        f.desktop.unconfirmedKeyGoesDown = false;
    };

    const RunOutcome outcome = f.run();

    QCOMPARE(outcome.kind, RunOutcome::Kind::Copied);
    QCOMPARE(outcome.reason, DeliveryReason::KeyUnconfirmed);
    QCOMPARE(outcome.toJson().value("reason").toString(), QString("keyUnconfirmed"));
    QCOMPARE(outcome.detail, QString("hyprctl did not answer"));
    QCOMPARE(f.lastBody(),
             QString("Done — paste with Super+V. Hyprland did not confirm the key. (hyprctl did not answer)"));
    QCOMPARE(f.entry(outcome.historyId).errorMessage,
             QString("Hyprland did not confirm the key: hyprctl did not answer."));
    QVERIFY(f.desktop.pasted.isEmpty());
    QCOMPARE(f.desktop.log.count("release Paste"), 0);
    // One press only, the verification copy's: no Paste was tried after it.
    QCOMPARE(f.desktop.log.count("press unconfirmed"), 1);
    QVERIFY(f.clipboardIs(answerText.toUtf8()));
    verifyCleanEnd(f);
}

void RunnerTests::lateCopyAfterAClipboardErrorDuringCaptureDoesNotReplaceTheClipboard() {
    // The clipboard cannot be read for a moment right after the Copy key went
    // out, and the window copies after the run has given up.
    Fixture f;
    f.desktop.copyDelayMs = 100;
    f.desktop.onEvent = [&f](const QString &line) {
        if (line == "press Copy") {
            f.desktop.failClipboardReads = true;
            f.clock.after(50, [&f] { f.desktop.failClipboardReads = false; });
        }
    };

    const RunOutcome outcome = f.run();
    f.clock.advance(2000);

    QCOMPARE(outcome.kind, RunOutcome::Kind::Failed);
    QCOMPARE(outcome.error->code, ErrorCode::Clipboard);
    QVERIFY(f.model.requests.isEmpty());
    QVERIFY(f.clipboardIs(previousClipboard));
    verifyCleanEnd(f);
}

void RunnerTests::noticeComesBeforeTheWaitForALateCopy() {
    // "No text selected" is shown when the copy's time is up; the wait for a
    // late copy comes after it and delays nothing the user sees.
    Fixture f;
    f.desktop.copyDelayMs = f.config.captureTimeoutMs + 100;
    qint64 toldAt = -1;
    f.notifier.onShow = [&f, &toldAt](const Notice &notice) {
        if (notice.body == QString("No text selected"))
            toldAt = f.clock.elapsedMs();
    };
    const qint64 startedAt = f.clock.elapsedMs();

    const RunOutcome outcome = f.run();

    QCOMPARE(outcome.kind, RunOutcome::Kind::NoSelection);
    QVERIFY(toldAt >= 0);
    QVERIFY2(toldAt - startedAt <= f.config.captureTimeoutMs + 50, qPrintable(QString::number(toldAt - startedAt)));
    QVERIFY(f.clock.elapsedMs() - startedAt >= f.config.captureTimeoutMs + 100);
    QVERIFY(f.clipboardIs(previousClipboard));
    verifyCleanEnd(f);
}

void RunnerTests::failingToSaveTheOutcomeChangesNothing() {
    // The fourth save is the one of step 12, after the paste.
    Fixture f;
    f.history.failSaveNumber = 4;

    const RunOutcome outcome = f.run();

    QCOMPARE(outcome.kind, RunOutcome::Kind::PasteSent);
    QCOMPARE(f.desktop.pasted, QList<QByteArray>{answerText.toUtf8()});
    QCOMPARE(f.lastBody(), QString("Paste sent"));
    // The entry stays as the last good save left it…
    const HistoryEntry entry = f.entry(outcome.historyId);
    QCOMPARE(entry.status, EntryStatus::Running);
    QCOMPARE(entry.stage, EntryStage::Delivery);
    QCOMPARE(entry.result, answerText);
    verifyCleanEnd(f);

    // …and the next run marks it interrupted.
    f.history.failSaveNumber = 0;
    f.desktop.selection = selectedText;
    QCOMPARE(f.run().kind, RunOutcome::Kind::PasteSent);
    QCOMPARE(f.entry(outcome.historyId).status, EntryStatus::Interrupted);
}

void RunnerTests::resultThatCanBeNeitherSavedNorCopiedSaysSo() {
    Fixture f;
    f.history.failSaveNumber = 3;
    f.model.onRequest = [&f] { f.desktop.failClipboardWrites = true; };

    const RunOutcome outcome = f.run();

    QCOMPARE(outcome.kind, RunOutcome::Kind::Failed);
    QCOMPARE(outcome.error->code, ErrorCode::HistoryWrite);
    // Saying "it is on the clipboard" would send the user looking for a
    // result that exists nowhere.
    QCOMPARE(outcome.error->message, QString("The result could not be saved to history or put on the clipboard."));
    QCOMPARE(f.lastBody(), outcome.error->message);
    QVERIFY(f.desktop.pasted.isEmpty());
    QCOMPARE(f.desktop.log.count("release Paste"), 0);
    verifyCleanEnd(f);
}

void RunnerTests::cancellationsAfterWorkingAndBeforeDeliveryKeepTheEntry() {
    {
        // Cancel pressed on the "Working…" notice, before the request goes out.
        Fixture f;
        f.notifier.onShow = [&f](const Notice &notice) {
            if (notice.body == QString("Working…"))
                f.token.cancel();
        };

        const RunOutcome outcome = f.run();

        QCOMPARE(outcome.kind, RunOutcome::Kind::Cancelled);
        QVERIFY(f.model.requests.isEmpty());
        const HistoryEntry entry = f.entry(outcome.historyId);
        QCOMPARE(entry.status, EntryStatus::Cancelled);
        QCOMPARE(entry.stage, EntryStage::Generation);
        QVERIFY(!entry.prompt.isEmpty());
        QVERIFY(entry.result.isEmpty());
        QVERIFY(f.clipboardIs(previousClipboard));
        QCOMPARE(f.lastBody(), QString("Cancelled"));
        verifyCleanEnd(f);
    }
    {
        // Cancelled after the answer was saved and before anything was delivered.
        Fixture f;
        f.history.onSaved = [&f](int save) {
            if (save == 3)
                f.token.cancel();
        };

        const RunOutcome outcome = f.run();

        QCOMPARE(outcome.kind, RunOutcome::Kind::Cancelled);
        QCOMPARE(f.model.requests.size(), 1);
        const HistoryEntry entry = f.entry(outcome.historyId);
        QCOMPARE(entry.status, EntryStatus::Cancelled);
        QCOMPARE(entry.stage, EntryStage::Delivery);
        QCOMPARE(entry.result, answerText);
        QVERIFY(!entry.delivery.has_value());
        QVERIFY(f.desktop.pasted.isEmpty());
        QCOMPARE(f.desktop.log.count("release Paste"), 0);
        QVERIFY(f.clipboardIs(previousClipboard));
        verifyCleanEnd(f);
    }
    {
        // The same moment in a retry, which has no other one after the answer.
        Fixture f;
        const HistoryEntry old = f.storeEntry(EntryStatus::Failed, EntryStage::Generation);
        // storeEntry() was save 1; the retry's result is save 4.
        f.history.onSaved = [&f](int save) {
            if (save == 4)
                f.token.cancel();
        };

        const RunOutcome outcome = f.retry(old.id);

        QCOMPARE(outcome.kind, RunOutcome::Kind::Cancelled);
        QCOMPARE(f.model.requests.size(), 1);
        const HistoryEntry entry = f.entry(outcome.historyId);
        QCOMPARE(entry.status, EntryStatus::Cancelled);
        QCOMPARE(entry.result, answerText);
        QCOMPARE(entry.retryOf, old.id);
        QVERIFY(!entry.delivery.has_value());
        QVERIFY(f.desktopUntouched());
        verifyCleanEnd(f);
    }
}

void RunnerTests::keyRejectedAtCaptureIsReportedEvenWhenItsEntryCannotBeSaved() {
    Fixture f;
    f.desktop.rejectKeys = hyprlandAnswer;
    f.history.failSaveNumber = 1;

    const RunOutcome outcome = f.run();

    QCOMPARE(outcome.kind, RunOutcome::Kind::Failed);
    QCOMPARE(outcome.error->code, ErrorCode::KeyRejected);
    QVERIFY(outcome.historyId.isEmpty());
    QVERIFY(f.lastBody().contains(hyprlandAnswer));
    QVERIFY(!retryCommand(f.lastNotice()));
    QVERIFY(f.history.list().isEmpty());
    QVERIFY(f.clipboardIs(previousClipboard));
    verifyCleanEnd(f);
}

void RunnerTests::clipboardErrorAtDeliveryIsKeptInTheEntry() {
    // The clipboard cannot be read when delivery wants to save it: nothing is
    // pressed, the result is left for the user, and the entry says why.
    Fixture f;
    f.model.onRequest = [&f] { f.desktop.failClipboardReads = true; };

    const RunOutcome outcome = f.run();

    QCOMPARE(outcome.kind, RunOutcome::Kind::Copied);
    QCOMPARE(outcome.reason, DeliveryReason::ClipboardError);
    QVERIFY(!outcome.detail.isEmpty());
    QVERIFY(f.desktop.pasted.isEmpty());
    const HistoryEntry entry = f.entry(outcome.historyId);
    QCOMPARE(entry.status, EntryStatus::Succeeded);
    QCOMPARE(entry.errorMessage, outcome.detail);
    QVERIFY(f.lastBody().contains(outcome.detail));
    verifyCleanEnd(f);
}

void RunnerTests::lateCopyAfterACancelledDeliveryDoesNotReplaceTheUsersClipboard() {
    // Cancelled while a slow window still owes the verification copy. The
    // user is told at once and their clipboard goes back; the copy that
    // arrives after that does not take its place.
    Fixture f;
    int copyPresses = 0;
    qint64 pressedAt = -1;
    qint64 toldAt = -1;
    f.model.onRequest = [&f] { f.desktop.copyDelayMs = 100; };
    f.desktop.onEvent = [&f, &copyPresses, &pressedAt](const QString &line) {
        // The first Copy is the capture's, the second the verification's.
        if (line == "press Copy" && ++copyPresses == 2) {
            pressedAt = f.clock.elapsedMs();
            f.clock.after(60, [&f] { f.token.cancel(); });
        }
    };
    f.notifier.onShow = [&f, &toldAt](const Notice &notice) {
        if (notice.body == QString("Cancelled"))
            toldAt = f.clock.elapsedMs();
    };

    const RunOutcome outcome = f.run();
    f.clock.advance(2000);

    QCOMPARE(outcome.kind, RunOutcome::Kind::Cancelled);
    QVERIFY(f.desktop.pasted.isEmpty());
    QCOMPARE(f.desktop.log.count("release Paste"), 0);
    QVERIFY(f.clipboardIs(previousClipboard));
    QCOMPARE(f.desktop.clipboardMark, ClipboardMark::Sensitive);
    // Told before the wait for the late copy, which lands 100 ms after the press.
    QVERIFY(pressedAt >= 0);
    QVERIFY(toldAt >= 0);
    QVERIFY2(toldAt < pressedAt + 100, qPrintable(QString("%1 / %2").arg(toldAt).arg(pressedAt)));
    const HistoryEntry entry = f.entry(outcome.historyId);
    QCOMPARE(entry.status, EntryStatus::Cancelled);
    QCOMPARE(entry.result, answerText);
    QVERIFY(!entry.delivery.has_value());
    verifyCleanEnd(f);
}

QTEST_GUILESS_MAIN(RunnerTests)
#include "runner_tests.moc"
