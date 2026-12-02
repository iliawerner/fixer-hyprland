#include "runner.h"

#include <QFileInfo>
#include <QJsonValue>

#include <utility>

#include "capture.h"
#include "log.h"
#include "textutil.h"

namespace fixer {

namespace {

// The headline of a notice shown before any action is known (a retry whose
// entry could not be loaded yet).
const QString fixerName = "Fixer";

// Names typed on the command line and ids read back from history are shown
// in messages; they are kept to one bounded line like any text Fixer did not
// produce itself.
constexpr int maxShownNameChars = 80;
constexpr int maxShownReasonChars = 200;

bool isCancelled(const CancelToken *cancel) {
    return cancel && cancel->isCancelled();
}

QString shown(const QString &text) {
    return singleLine(text, maxShownNameChars);
}

// A reason that is already a sentence, ready to follow a colon inside another
// sentence: without its final period, and without the capital of "The …" that
// would otherwise stand in the middle of the new sentence.
QString clause(const QString &sentence) {
    QString text = singleLine(sentence, maxShownReasonChars);
    while (text.endsWith('.'))
        text.chop(1);
    if (text.startsWith("The "))
        text[0] = 't';
    return text;
}

QString keyRejectedMessage(const QString &answer) {
    return QString("Hyprland did not accept the key: %1.").arg(answer);
}

// For a key Hyprland was asked to press and never confirmed: it may have
// pressed it, so "did not accept" would say more than anyone knows.
QString keyUnconfirmedMessage(const QString &detail) {
    return QString("Hyprland did not confirm the key: %1.").arg(detail);
}

// What the history entry says when the result was left on the clipboard for
// a reason that has a technical cause; empty for the reasons that have none.
QString deliveryErrorMessage(const DeliveryResult &delivered) {
    switch (delivered.reason) {
    case DeliveryReason::KeyRejected:
        return keyRejectedMessage(delivered.detail);
    case DeliveryReason::KeyUnconfirmed:
        return keyUnconfirmedMessage(delivered.detail);
    case DeliveryReason::PasteUnconfirmed:
        return QString("Hyprland did not confirm the paste: %1.").arg(delivered.detail);
    case DeliveryReason::ClipboardError:
        // Delivery's detail for the clipboard is a sentence already.
        return delivered.detail.isEmpty() ? QString("The clipboard could not be used.") : delivered.detail;
    case DeliveryReason::None:
    case DeliveryReason::CopyOnly:
    case DeliveryReason::WindowChanged:
    case DeliveryReason::Terminal:
    case DeliveryReason::SelectionChanged:
    case DeliveryReason::SelectionGone:
    case DeliveryReason::Cancelled:
        break;
    }
    return {};
}

Error historyWriteError(const Error &cause) {
    return Error{ErrorCode::HistoryWrite, "The history entry could not be written.", cause.detail};
}

Error incompleteError() {
    return Error{ErrorCode::Incomplete,
                 "Gemini returned an incomplete response. The partial result is in history.", {}};
}

// Why a loaded action may not run, or nothing when it may.
std::optional<Error> refusalOf(const Action &action) {
    // {voice} first: an action imported from the Mac arrives switched off for
    // exactly this reason, and "switched off" alone would not say why.
    if (action.usesVoice())
        return Error{ErrorCode::VoiceUnsupported,
                     QString("The action \"%1\" uses {voice}, which this version does not support.")
                         .arg(shown(action.file)),
                     {}};
    if (!action.enabled)
        return Error{ErrorCode::ActionDisabled,
                     QString("The action \"%1\" is switched off.").arg(shown(action.file)), {}};
    return std::nullopt;
}

// The error of a capture that neither produced text nor needs special
// handling (no selection, a rejected key and a cancellation are handled by
// the caller).
Error captureError(const CaptureResult &capture, const Config &config) {
    switch (capture.status) {
    case CaptureResult::Status::WindowChanged:
        return Error{ErrorCode::WindowChanged, "The window changed before the selection could be read.", {}};
    case CaptureResult::Status::TooLong:
        return Error{ErrorCode::InputTooLong,
                     QString("The selection is longer than %1 characters.").arg(config.maxInputChars),
                     capture.detail};
    case CaptureResult::Status::StrictMismatch:
        return Error{ErrorCode::StrictMismatch, "The copied text does not match the selection.", {}};
    case CaptureResult::Status::Captured:
    case CaptureResult::Status::NoSelection:
    case CaptureResult::Status::KeyRejected:
    case CaptureResult::Status::KeyUnconfirmed:
    case CaptureResult::Status::ClipboardError:
    case CaptureResult::Status::Cancelled:
        break;
    }
    return Error{ErrorCode::Clipboard, "The clipboard could not be used.", capture.detail};
}

ActionSnapshot snapshotOf(const Action &action, const QString &model) {
    ActionSnapshot snapshot;
    snapshot.file = action.file;
    snapshot.id = action.id;
    snapshot.name = action.name;
    snapshot.promptTemplate = action.prompt;
    snapshot.modelName = model;
    snapshot.outputMode = action.output;
    return snapshot;
}

// The action a retry fills its prompt from: only the template and the output
// mode matter, and both come from the snapshot, not from the file as it is now.
Action actionFromSnapshot(const ActionSnapshot &snapshot) {
    Action action;
    action.file = snapshot.file;
    action.id = snapshot.id;
    action.name = snapshot.name;
    action.model = snapshot.modelName;
    action.prompt = snapshot.promptTemplate;
    action.output = snapshot.outputMode;
    return action;
}

// Ends every run that took the lock, on every path out of it: expired history
// goes, the notifications are handed over and the lock is released. Doing it
// in a destructor means no early return can forget a step.
class LockedRun {
public:
    explicit LockedRun(const RunnerDeps &deps) : m_deps(deps) {}
    LockedRun(const LockedRun &) = delete;
    LockedRun &operator=(const LockedRun &) = delete;

    // The one-time note about Google was shown in this run. Whether it
    // counts is settled at the end, so nothing waits for it before the
    // request.
    void noteDisclosureShown() { m_disclosureShown = true; }

    ~LockedRun() {
        // Only when the retention is known beyond doubt, see retentionIsKnown().
        if (retentionIsKnown(m_deps.config, m_deps.paths.configFile, m_deps.clock->now())) {
            const int purged = m_deps.history->purgeExpired(m_deps.config.retentionDays);
            debugStep(QString("finish: %1 expired entries deleted").arg(purged));
        } else {
            debugStep("finish: the retention is in doubt, so no entry was deleted");
        }
        m_deps.notifier->flush();
        if (m_deps.disclosure) {
            // The note counts as shown only when the notification program
            // took it; otherwise the next request shows it again.
            const bool handedOver = m_deps.disclosure->flush();
            if (m_disclosureShown)
                markDisclosed(handedOver);
        }
        m_deps.lock->release();
    }

private:
    // The marker file is only a flag: if it cannot be written, the note shows
    // once more next time, which is harmless.
    void markDisclosed(bool handedOver) const {
        const QString marker = m_deps.paths.disclosedFile;
        const bool written = handedOver && ensurePrivateDirectory(QFileInfo(marker).absolutePath()).ok() &&
                             writeFileAtomically(marker, {}, false).ok();
        debugStep(QString("disclosure: handed over %1, marked %2").arg(handedOver ? 1 : 0).arg(written ? 1 : 0));
    }

    const RunnerDeps &m_deps;
    bool m_disclosureShown = false;
};

// Step 1. Outside Hyprland nothing can be trusted, not even a notification
// program, so the caller prints the error and nothing is shown. In a Hyprland
// session where a program is missing, notifications work, and a hotkey has no
// terminal: the notice is the only way the user learns what to install.
std::optional<RunOutcome> refuseUnsupported(const RunnerDeps &deps, RunOutcome outcome, const QString &noticeName) {
    std::optional<Error> reason = deps.desktop->unavailableReason();
    if (!reason)
        return std::nullopt;
    if (reason->code == ErrorCode::MissingTool) {
        deps.notifier->show(deps.messages->failed(noticeName, *reason, {}));
        deps.notifier->flush();
    }
    outcome.kind = RunOutcome::Kind::Failed;
    outcome.error = std::move(reason);
    return outcome;
}

// Step 2 when the lock was not taken. Nothing is held, so only the notice is
// handed over before the process ends.
RunOutcome notAcquired(const RunnerDeps &deps, const RunLock::Attempt &attempt, RunOutcome outcome,
                       const QString &noticeName) {
    if (attempt.state == RunLock::State::Busy) {
        outcome.kind = RunOutcome::Kind::Busy;
        outcome.error = Error{ErrorCode::Busy, "Another run is in progress.", {}};
        deps.notifier->show(deps.messages->busy(attempt.holder.actionName));
    } else {
        outcome.kind = RunOutcome::Kind::Failed;
        outcome.error =
            Error{ErrorCode::Internal, QString("The run lock could not be taken: %1.").arg(clause(attempt.error)), {}};
        deps.notifier->show(deps.messages->failed(noticeName, *outcome.error, {}));
    }
    deps.notifier->flush();
    debugStep(QString("lock: not taken, state %1").arg(int(attempt.state)));
    return outcome;
}

// Step 2 after the lock was taken. Nobody else can be running now, so every
// entry still marked running, the stale run's included, belongs to a process
// that died.
void markDeadRuns(const RunnerDeps &deps) {
    const bool stale = deps.lock->takeStaleRun().has_value();
    const int marked = deps.history->markInterrupted({});
    debugStep(QString("lock: taken, stale run %1, %2 entries interrupted").arg(stale ? 1 : 0).arg(marked));
}

// What steps 7 to 12 need, whether they follow a capture (run) or an old
// entry (retry).
struct Job {
    ActionSnapshot snapshot;
    Action promptAction;              // the template and the output mode
    std::optional<QByteArray> source; // the selection exactly as captured; none when the run has no source
    WindowInfo window;                // the window the result is for; empty for a retry, which never pastes
    QString windowClass;
    QString windowTitle;
    QString retryOf;
    QString apiKey;
    bool allowPaste = true;
};

// One run after the lock was taken: the outcome being built, the history
// entry and the notices, in the order runner.h lists.
class Session {
public:
    Session(const RunnerDeps &deps, LockedRun &locked, RunOutcome outcome, QString noticeName)
        : m_deps(deps), m_locked(locked), m_outcome(std::move(outcome)), m_noticeName(std::move(noticeName)) {}

    RunOutcome runAction(const QString &name);
    RunOutcome retryEntry(const QString &historyId);

private:
    // Endings.
    RunOutcome stop(RunOutcome::Kind kind, const Notice &notice, std::optional<Error> error = std::nullopt);
    RunOutcome failed(const Error &error, const QString &retryId = {});
    RunOutcome cancelledBeforeEntry();
    RunOutcome cancelEntry();
    RunOutcome failGeneration(const Error &error);
    RunOutcome keepPartial(const QString &partial);
    RunOutcome deliverUnsaved(const Job &job, const QByteArray &result, const Error &cause);
    RunOutcome recordDelivery(const DeliveryResult &delivered);

    // Steps.
    void takeAction(const Action &action);
    Result<QString> readKey(const QString &model);
    std::optional<RunOutcome> capture(const Action &action, const ActionSnapshot &snapshot, const WindowInfo &window,
                                      std::optional<QByteArray> &source);
    std::optional<RunOutcome> afterCapture(const Action &action, const ActionSnapshot &snapshot,
                                           const WindowInfo &window, const CaptureResult &captured,
                                           std::optional<QByteArray> &source);
    RunOutcome keyRejectedAtCapture(const ActionSnapshot &snapshot, const WindowInfo &window, const QString &answer,
                                    bool unconfirmed);
    Result<HistoryEntry> loadForRetry(const QString &historyId) const;
    RunOutcome generateAndDeliver(const Job &job);
    void discloseOnce();
    void saveQuietly();

    const RunnerDeps &m_deps;
    LockedRun &m_locked;
    RunOutcome m_outcome;
    QString m_noticeName;
    HistoryEntry m_entry;
};

RunOutcome Session::stop(RunOutcome::Kind kind, const Notice &notice, std::optional<Error> error) {
    m_deps.notifier->show(notice);
    m_outcome.kind = kind;
    m_outcome.error = std::move(error);
    return m_outcome;
}

RunOutcome Session::failed(const Error &error, const QString &retryId) {
    return stop(RunOutcome::Kind::Failed, m_deps.messages->failed(m_noticeName, error, retryId), error);
}

RunOutcome Session::cancelledBeforeEntry() {
    debugStep("cancel: before the entry");
    return stop(RunOutcome::Kind::Cancelled, m_deps.messages->cancelled(m_noticeName));
}

// A save in steps 9 to 12 that fails changes nothing about the run: the entry
// keeps its last good state on disk and the next run marks it interrupted.
void Session::saveQuietly() {
    if (!m_deps.history->save(m_entry).ok())
        debugStep("history: save failed");
}

// A cancellation once the entry exists: whatever the entry holds (the prompt,
// the result) stays, and it says the run was cancelled.
RunOutcome Session::cancelEntry() {
    m_entry.status = EntryStatus::Cancelled;
    m_entry.delivery.reset();
    saveQuietly();
    debugStep("cancel: entry saved");
    return stop(RunOutcome::Kind::Cancelled, m_deps.messages->cancelled(m_noticeName));
}

RunOutcome Session::failGeneration(const Error &error) {
    m_entry.status = EntryStatus::Failed;
    m_entry.errorMessage = error.message;
    saveQuietly();
    return failed(error, m_entry.id);
}

// An answer that was cut off is never delivered: half a sentence pasted over
// the selection would destroy the user's text. It is kept in history instead.
RunOutcome Session::keepPartial(const QString &partial) {
    const Error error = incompleteError();
    m_entry.status = EntryStatus::Failed;
    m_entry.result = partial;
    m_entry.errorMessage = error.message;
    saveQuietly();
    return stop(RunOutcome::Kind::Incomplete, m_deps.messages->incomplete(m_noticeName), error);
}

// Step 10 when the result could not be saved: it must not be pasted, because
// then it would exist nowhere but in the window. The clipboard keeps it.
RunOutcome Session::deliverUnsaved(const Job &job, const QByteArray &result, const Error &cause) {
    DeliveryOptions options = DeliveryOptions::fromConfig(m_deps.config);
    options.allowPaste = false;
    const DeliveryResult left =
        deliverResult(*m_deps.desktop, *m_deps.clock, m_deps.cancel, job.window, job.source, result, options);
    debugStep(QString("delivery: unsaved result, outcome %1").arg(deliveryOutcomeName(left.outcome)));
    // When even the clipboard refused it, saying "it is on the clipboard"
    // would send the user looking for a result that exists nowhere.
    const QString message = left.outcome == DeliveryOutcome::HistoryOnly
                                ? "The result could not be saved to history or put on the clipboard."
                                : "The result could not be saved to history. It is on the clipboard.";
    const Error error{ErrorCode::HistoryWrite, message, cause.detail};
    return failed(error, m_entry.id);
}

// Step 12.
RunOutcome Session::recordDelivery(const DeliveryResult &delivered) {
    m_entry.status = EntryStatus::Succeeded;
    m_entry.delivery = delivered.outcome;
    m_outcome.reason = delivered.reason;
    switch (delivered.outcome) {
    case DeliveryOutcome::PasteSent:
        saveQuietly();
        return stop(RunOutcome::Kind::PasteSent, m_deps.messages->pasteSent(m_noticeName));
    case DeliveryOutcome::Copied:
        // The reasons with a technical cause keep it: in the entry, in the
        // outcome and, through the outcome, in the notification.
        m_entry.errorMessage = deliveryErrorMessage(delivered);
        if (!m_entry.errorMessage.isEmpty())
            m_outcome.detail = delivered.detail;
        saveQuietly();
        return stop(RunOutcome::Kind::Copied,
                    m_deps.messages->copied(m_noticeName, delivered.reason, m_outcome.detail));
    case DeliveryOutcome::HistoryOnly:
        break;
    }
    const Error error{ErrorCode::Clipboard, "The clipboard could not be written. The result is in history.",
                      delivered.detail};
    m_entry.errorMessage = error.message;
    saveQuietly();
    return stop(RunOutcome::Kind::HistoryOnly, m_deps.messages->failed(m_noticeName, error, m_entry.id), error);
}

void Session::takeAction(const Action &action) {
    m_outcome.actionFile = action.file;
    m_outcome.actionName = action.name;
    m_noticeName = action.name;
    m_deps.lock->describe(action.name, {});
}

// Step 5. The key stays in memory: it is handed to the model client and
// nowhere else.
Result<QString> Session::readKey(const QString &model) {
    const SecretLookup lookup = m_deps.secrets->lookup();
    if (lookup.error)
        return *lookup.error;
    if (lookup.source == SecretLookup::Source::None || lookup.key.isEmpty())
        return Error{ErrorCode::NoKey, "No Gemini API key is set. Run fixer key set.", {}};
    if (!isValidModelId(model))
        return Error{ErrorCode::InvalidModel, QString("Invalid model id: \"%1\".").arg(shown(model)), {}};
    debugStep(QString("key: found, source %1").arg(int(lookup.source)));
    return lookup.key;
}

// Step 6. Leaves the selection in `source` and returns nothing when the run
// goes on; otherwise returns how the run ended.
std::optional<RunOutcome> Session::capture(const Action &action, const ActionSnapshot &snapshot,
                                           const WindowInfo &window, std::optional<QByteArray> &source) {
    if (!action.needsCapture())
        return std::nullopt;
    const CaptureResult captured = captureSelection(*m_deps.desktop, *m_deps.clock, m_deps.cancel, window,
                                                    CaptureOptions::fromConfig(m_deps.config));
    debugStep(QString("capture: status %1, %2 chars in %3 ms")
                  .arg(int(captured.status))
                  .arg(codePointCount(QString::fromUtf8(captured.text)))
                  .arg(captured.elapsedMs));
    std::optional<RunOutcome> ended = afterCapture(action, snapshot, window, captured, source);
    // The run is over and the user has been told, so this costs them nothing:
    // a window that was asked to copy and has not answered may still do so,
    // and its copy must not replace the clipboard that capture has just put
    // back. A run that goes on is not held up for it (runner.h, step 6).
    if (ended && captured.lateCopyPossible)
        guardAgainstLateCopy(*m_deps.desktop, *m_deps.clock, captured.restored, ClipboardMark::Sensitive);
    return ended;
}

// What a capture means for the run; nothing when the run goes on.
std::optional<RunOutcome> Session::afterCapture(const Action &action, const ActionSnapshot &snapshot,
                                                const WindowInfo &window, const CaptureResult &captured,
                                                std::optional<QByteArray> &source) {
    switch (captured.status) {
    case CaptureResult::Status::Captured:
        source = captured.text;
        return std::nullopt;
    case CaptureResult::Status::NoSelection:
        // An Append action without {text} only uses a selection when there is one.
        if (!action.usesSelection())
            return std::nullopt;
        return stop(RunOutcome::Kind::NoSelection, m_deps.messages->noSelection(m_noticeName));
    case CaptureResult::Status::Cancelled:
        return cancelledBeforeEntry();
    case CaptureResult::Status::KeyRejected:
        return keyRejectedAtCapture(snapshot, window, captured.detail, false);
    case CaptureResult::Status::KeyUnconfirmed:
        return keyRejectedAtCapture(snapshot, window, captured.detail, true);
    case CaptureResult::Status::WindowChanged:
    case CaptureResult::Status::TooLong:
    case CaptureResult::Status::StrictMismatch:
    case CaptureResult::Status::ClipboardError:
        break;
    }
    return failed(captureError(captured, m_deps.config));
}

// A key Hyprland refused is the one capture failure worth keeping in history:
// its answer is what a bug report needs. There is no text, so no Retry.
RunOutcome Session::keyRejectedAtCapture(const ActionSnapshot &snapshot, const WindowInfo &window,
                                         const QString &answer, bool unconfirmed) {
    const Error error{ErrorCode::KeyRejected, unconfirmed ? keyUnconfirmedMessage(answer) : keyRejectedMessage(answer),
                      answer};
    m_entry = m_deps.history->begin();
    m_entry.action = snapshot;
    m_entry.windowClass = window.windowClass;
    m_entry.windowTitle = window.title;
    m_entry.status = EntryStatus::Failed;
    m_entry.stage = EntryStage::Capture;
    m_entry.errorMessage = error.message;
    if (m_deps.history->save(m_entry).ok()) {
        m_outcome.historyId = m_entry.id;
        m_deps.lock->describe(snapshot.name, m_entry.id);
    }
    return failed(error);
}

RunOutcome Session::runAction(const QString &name) {
    // Step 3.
    Result<Action> loaded = m_deps.actions->load(name);
    if (!loaded.ok())
        return failed(loaded.error());
    const Action action = loaded.take();
    takeAction(action);
    if (const std::optional<Error> refusal = refusalOf(action))
        return failed(*refusal);
    debugStep(QString("action: loaded, needs capture %1").arg(action.needsCapture() ? 1 : 0));

    // Step 4, before the keyring, whose unlock prompt would take the focus.
    const Result<WindowInfo> window = m_deps.desktop->activeWindow();
    if (!window.ok())
        return failed(window.error());
    debugStep("window: found");

    // Step 5.
    const QString model = action.model.isEmpty() ? m_deps.config.defaultModel : action.model;
    const Result<QString> key = readKey(model);
    if (!key.ok())
        return failed(key.error());
    if (isCancelled(m_deps.cancel))
        return cancelledBeforeEntry();

    // Step 6.
    const ActionSnapshot snapshot = snapshotOf(action, model);
    std::optional<QByteArray> source;
    if (std::optional<RunOutcome> ended = capture(action, snapshot, window.value(), source))
        return *ended;
    if (isCancelled(m_deps.cancel))
        return cancelledBeforeEntry();

    Job job;
    job.snapshot = snapshot;
    job.promptAction = action;
    job.source = source;
    job.window = window.value();
    job.windowClass = window.value().windowClass;
    job.windowTitle = window.value().title;
    job.apiKey = key.value();
    return generateAndDeliver(job);
}

Result<HistoryEntry> Session::loadForRetry(const QString &historyId) const {
    if (!historyId.isEmpty())
        return m_deps.history->load(historyId);
    std::optional<HistoryEntry> newest = m_deps.history->latest();
    if (!newest)
        return Error{ErrorCode::HistoryRead, "There is nothing in history to repeat.", {}};
    return *newest;
}

RunOutcome Session::retryEntry(const QString &historyId) {
    Result<HistoryEntry> loaded = loadForRetry(historyId);
    if (!loaded.ok())
        return failed(loaded.error());
    const HistoryEntry previous = loaded.take();
    m_outcome.actionFile = previous.action.file;
    m_outcome.actionName = previous.action.name;
    m_noticeName = previous.action.name;
    m_deps.lock->describe(previous.action.name, {});
    if (previous.stage == EntryStage::Capture)
        return failed(Error{ErrorCode::Usage, "That operation has no text to repeat.", {}});

    const Result<QString> key = readKey(previous.action.modelName);
    if (!key.ok())
        return failed(key.error());
    if (isCancelled(m_deps.cancel))
        return cancelledBeforeEntry();

    Job job;
    job.snapshot = previous.action;
    job.promptAction = actionFromSnapshot(previous.action);
    if (!previous.sourceText.isEmpty())
        job.source = previous.sourceText.toUtf8();
    job.windowClass = previous.windowClass;
    job.windowTitle = previous.windowTitle;
    job.retryOf = previous.id;
    job.apiKey = key.value();
    job.allowPaste = false;
    return generateAndDeliver(job);
}

// The one-time note that text goes to Google, on its own notifier so the
// run's notification does not replace it. It is started and not waited for,
// like every notice; LockedRun marks it as shown when the run ends.
void Session::discloseOnce() {
    if (!m_deps.disclosure || QFileInfo::exists(m_deps.paths.disclosedFile))
        return;
    m_deps.disclosure->show(m_deps.messages->disclosure());
    m_locked.noteDisclosureShown();
    debugStep("disclosure: shown");
}

// Steps 7 to 12: the source is on disk before anything is sent, and the
// result is on disk before anything is pasted.
RunOutcome Session::generateAndDeliver(const Job &job) {
    // Step 7.
    m_entry = m_deps.history->begin();
    m_entry.action = job.snapshot;
    m_entry.windowClass = job.windowClass;
    m_entry.windowTitle = job.windowTitle;
    m_entry.sourceText = job.source ? QString::fromUtf8(*job.source) : QString();
    m_entry.retryOf = job.retryOf;
    m_entry.stage = EntryStage::Generation;
    const VoidResult created = m_deps.history->save(m_entry);
    if (!created.ok())
        return failed(historyWriteError(created.error()));
    m_outcome.historyId = m_entry.id;
    m_deps.lock->describe(job.snapshot.name, m_entry.id);

    // Step 8.
    m_entry.prompt = buildPrompt(job.promptAction, m_entry.sourceText);
    const VoidResult prompted = m_deps.history->save(m_entry);
    if (!prompted.ok())
        return failed(historyWriteError(prompted.error()), m_entry.id);
    debugStep(QString("history: entry written, prompt %1 chars").arg(codePointCount(m_entry.prompt)));
    m_deps.notifier->show(m_deps.messages->working(m_noticeName));
    discloseOnce();
    if (isCancelled(m_deps.cancel))
        return cancelEntry();

    // Step 9.
    const qint64 askedAt = m_deps.clock->elapsedMs();
    const GenerateResult answer =
        m_deps.model->generate(GenerateRequest{job.snapshot.modelName, m_entry.prompt, job.apiKey}, m_deps.cancel);
    debugStep(QString("model: kind %1, %2 chars in %3 ms")
                  .arg(int(answer.kind))
                  .arg(codePointCount(answer.text))
                  .arg(m_deps.clock->elapsedMs() - askedAt));
    switch (answer.kind) {
    case GenerateResult::Kind::Cancelled:
        return cancelEntry();
    case GenerateResult::Kind::Failed:
        return failGeneration(answer.error);
    case GenerateResult::Kind::Incomplete:
        return keepPartial(answer.text);
    case GenerateResult::Kind::Success:
        break;
    }

    // Step 10.
    const std::optional<QString> sourceText =
        job.source ? std::optional<QString>(m_entry.sourceText) : std::optional<QString>();
    m_entry.result = composeOutput(job.snapshot.outputMode, sourceText, answer.text);
    m_entry.stage = EntryStage::Delivery;
    const QByteArray result = m_entry.result.toUtf8();
    const VoidResult stored = m_deps.history->save(m_entry);
    if (!stored.ok())
        return deliverUnsaved(job, result, stored.error());

    // Step 11. A retry never pastes, and deliverResult() does not look at the
    // token when it only fills the clipboard, so the check happens here too.
    if (isCancelled(m_deps.cancel))
        return cancelEntry();
    DeliveryOptions options = DeliveryOptions::fromConfig(m_deps.config);
    options.allowPaste = job.allowPaste;
    const DeliveryResult delivered =
        deliverResult(*m_deps.desktop, *m_deps.clock, m_deps.cancel, job.window, job.source, result, options);

    // Step 12, or the end of a run cancelled during delivery.
    RunOutcome ended = delivered.reason == DeliveryReason::Cancelled ? cancelEntry() : recordDelivery(delivered);
    // The user has been told. A window that still owes the verification copy
    // may answer now, and its copy must not replace what delivery left on
    // the clipboard.
    if (delivered.toGuard)
        guardAgainstLateCopy(*m_deps.desktop, *m_deps.clock, *delivered.toGuard, delivered.guardMark);
    return ended;
}

} // namespace

int RunOutcome::exitCode() const {
    return kind == Kind::PasteSent || kind == Kind::Copied ? 0 : 1;
}

QJsonObject RunOutcome::toJson() const {
    const auto textOrNull = [](const QString &text) {
        return text.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(text);
    };
    QJsonObject object;
    object.insert("outcome", runOutcomeName(kind));
    object.insert("action", textOrNull(actionFile));
    object.insert("historyId", textOrNull(historyId));
    object.insert("reason", textOrNull(deliveryReasonName(reason)));
    object.insert("detail", textOrNull(detail));
    if (error) {
        QJsonObject errorObject;
        errorObject.insert("code", errorCodeName(error->code));
        errorObject.insert("message", error->message);
        object.insert("error", errorObject);
    } else {
        object.insert("error", QJsonValue(QJsonValue::Null));
    }
    return object;
}

QString runOutcomeName(RunOutcome::Kind kind) {
    switch (kind) {
    case RunOutcome::Kind::PasteSent: return "pasteSent";
    case RunOutcome::Kind::Copied: return "copied";
    case RunOutcome::Kind::HistoryOnly: return "historyOnly";
    case RunOutcome::Kind::NoSelection: return "noSelection";
    case RunOutcome::Kind::Busy: return "busy";
    case RunOutcome::Kind::Cancelled: return "cancelled";
    case RunOutcome::Kind::Incomplete: return "incomplete";
    case RunOutcome::Kind::Failed: return "failed";
    }
    return "failed";
}

QString deliveryReasonName(DeliveryReason reason) {
    switch (reason) {
    case DeliveryReason::None: return {};
    case DeliveryReason::CopyOnly: return "copyOnly";
    case DeliveryReason::WindowChanged: return "windowChanged";
    case DeliveryReason::Terminal: return "terminal";
    case DeliveryReason::SelectionChanged: return "selectionChanged";
    case DeliveryReason::SelectionGone: return "selectionGone";
    case DeliveryReason::KeyRejected: return "keyRejected";
    case DeliveryReason::KeyUnconfirmed: return "keyUnconfirmed";
    case DeliveryReason::PasteUnconfirmed: return "pasteUnconfirmed";
    case DeliveryReason::ClipboardError: return "clipboardError";
    case DeliveryReason::Cancelled: return "cancelled";
    }
    return {};
}

Runner::Runner(RunnerDeps deps) : m_deps(std::move(deps)) {}

RunOutcome Runner::run(const QString &actionName) {
    RunOutcome outcome;
    outcome.actionFile = actionName;
    outcome.actionName = actionName;
    // Until the action is loaded, the only name there is is the one typed.
    const QString typedName = shown(actionName);
    if (std::optional<RunOutcome> refused = refuseUnsupported(m_deps, outcome, typedName))
        return *refused;

    const RunLock::Attempt attempt = m_deps.lock->tryAcquire();
    if (attempt.state != RunLock::State::Acquired)
        return notAcquired(m_deps, attempt, outcome, typedName);
    LockedRun locked(m_deps);
    markDeadRuns(m_deps);
    Session session(m_deps, locked, outcome, typedName);
    return session.runAction(actionName);
}

RunOutcome Runner::retry(const QString &historyId) {
    RunOutcome outcome;
    if (std::optional<RunOutcome> refused = refuseUnsupported(m_deps, outcome, fixerName))
        return *refused;

    const RunLock::Attempt attempt = m_deps.lock->tryAcquire();
    if (attempt.state != RunLock::State::Acquired)
        return notAcquired(m_deps, attempt, outcome, fixerName);
    LockedRun locked(m_deps);
    markDeadRuns(m_deps);
    Session session(m_deps, locked, outcome, fixerName);
    return session.retryEntry(historyId);
}

} // namespace fixer
