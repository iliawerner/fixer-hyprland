#pragma once

#include <QJsonObject>
#include <QString>

#include <optional>

#include "actions.h"
#include "cancel.h"
#include "clock.h"
#include "config.h"
#include "delivery.h"
#include "desktop.h"
#include "gemini.h"
#include "history.h"
#include "lock.h"
#include "messages.h"
#include "notify.h"
#include "paths.h"
#include "result.h"
#include "secrets.h"

namespace fixer {

// Everything a run talks to. The pointers must outlive the Runner; all are
// required except `disclosure`. Production wires the real implementations in
// cli.cpp; tests pass fakes.
struct RunnerDeps {
    Desktop *desktop = nullptr;
    ModelClient *model = nullptr;
    SecretStore *secrets = nullptr;
    ActionStore *actions = nullptr;
    HistoryStore *history = nullptr;
    Notifier *notifier = nullptr;
    // A second notifier for the one-time note that text goes to Google, so the
    // run's own notification never replaces it. Null when nothing can be shown
    // (--quiet, no notification program): then the note is not marked as shown.
    Notifier *disclosure = nullptr;
    RunLock *lock = nullptr;
    Clock *clock = nullptr;
    CancelToken *cancel = nullptr;
    const Messages *messages = nullptr;
    Config config;
    Paths paths;
};

// How a run ended.
struct RunOutcome {
    enum class Kind {
        PasteSent,   // the result was pasted into the window
        Copied,      // the result is on the clipboard; `reason` says why it was not pasted
        HistoryOnly, // the result is only in history
        NoSelection, // the action needs a selection and there was none
        Busy,        // another run is in progress
        Cancelled,
        Incomplete,  // the model's answer was cut off; the partial text is in history
        Failed,      // see `error`
    };
    Kind kind = Kind::Failed;
    QString actionFile;
    QString actionName;
    QString historyId;                 // empty when no entry was written
    DeliveryReason reason = DeliveryReason::None;
    QString detail;                    // Copied with reason KeyRejected, KeyUnconfirmed, PasteUnconfirmed or ClipboardError: the technical cause
    std::optional<Error> error;        // set for Failed, Incomplete, HistoryOnly and Busy

    // 0 for PasteSent and Copied, 1 for everything else.
    int exitCode() const;
    // {"outcome": "pasteSent", "action": "fix-grammar" | null, "historyId": "…" | null,
    //  "reason": "windowChanged" | null, "detail": "…" | null,
    //  "error": {"code": "…", "message": "…"} | null}
    QJsonObject toJson() const;
};

QString runOutcomeName(RunOutcome::Kind kind);       // "pasteSent", "copied", "historyOnly", "noSelection", "busy", "cancelled", "incomplete", "failed"
QString deliveryReasonName(DeliveryReason reason);   // "copyOnly", "windowChanged", "terminal", "selectionChanged", "selectionGone", "keyRejected", "keyUnconfirmed", "pasteUnconfirmed", "clipboardError", "cancelled"; empty for None

// One run, from the lock to the outcome. The order is fixed and is the point
// of this class: the source text is on disk before anything is sent, and the
// result is on disk before anything is pasted.
//
//   1. Refuse when the desktop cannot be used (Desktop::unavailableReason):
//      nothing is touched, outcome Failed with that error. For Unsupported
//      nothing is shown (the caller prints it); for MissingTool the error
//      notification is shown, because notifications work there.
//   2. Take the lock. Busy: show "Busy: <action>" and stop. A stale run left
//      by a dead process (RunLock::takeStaleRun) and any other entry still
//      marked running are marked interrupted (HistoryStore::markInterrupted).
//   3. Load the action. Not found, invalid, using {voice} or disabled: stop
//      with the error notification. {voice} is checked before "disabled", so
//      an imported voice action says why it cannot run.
//   4. Remember the active window. This is a read-only query, done before the
//      keyring is asked, because an unlock prompt would take the focus.
//   5. Read the API key and check the model id (the action's, or the default
//      model). No key or a keyring error: stop. Nothing on the desktop has
//      been changed so far.
//   6. Read the selection when the action needs it (capture.h).
//        no selection:   an action with {text} stops with "No text selected"
//                        and writes no entry; an Append action without {text}
//                        goes on without a source.
//        key rejected:   write an entry (action snapshot, window, no source
//                        text, status failed, stage capture, errorMessage
//                        "Hyprland did not accept the key: <answer>.") and
//                        stop with the error notification, which shows the
//                        answer and has no Retry button. A key Hyprland never
//                        confirmed and that brought no copy ends the same way,
//                        with "Hyprland did not confirm the key: <detail>."
//                        (the error code is KeyRejected for both).
//        anything else:  stop with the error notification, no entry.
//      Whenever the run stops here and the window may still answer the Copy
//      it was sent (CaptureResult::lateCopyPossible), guardAgainstLateCopy()
//      keeps the restored clipboard in place for its grace time, after the
//      notification is shown. A run that goes on is not held up for that.
//   7. Write the history entry: action snapshot, window class and title,
//      source text, status running, stage generation. If it cannot be written,
//      stop with a HistoryWrite error: nothing is sent anywhere.
//   8. Build the prompt and save it in the entry; if that save fails, stop as
//      in step 7. Show "Working…". When Paths::disclosedFile does not exist
//      and RunnerDeps::disclosure is set, show Messages::disclosure() there.
//      The file is created when the run ends, and only if that notifier's
//      flush() then confirms the note was handed over; otherwise the note is
//      shown again at the next run. Nothing waits for it before the request.
//      Failing to create the file is not an error of the run.
//   9. Ask the model.
//        cancelled:   entry cancelled, "Cancelled", outcome Cancelled.
//        failed:      entry failed with the error message, the error
//                     notification with Retry, outcome Failed.
//        incomplete:  entry failed, the raw partial answer saved as the
//                     result, stage stays generation, "The answer is
//                     incomplete — it is in history". Not delivered. Outcome
//                     Incomplete.
//  10. Compose the output, save it in the entry with stage delivery. If that
//      save fails, do not paste: call deliverResult() with allowPaste false
//      and end with outcome Failed and a HistoryWrite error whose message is
//      "The result could not be saved to history. It is on the clipboard."
//      (or "… to history or put on the clipboard." when the clipboard write
//      failed too), shown with Messages::failed().
//  11. Deliver (delivery.h). If the run was cancelled before delivery started,
//      or delivery returns reason Cancelled: entry cancelled with the result
//      kept in it and no delivery value, "Cancelled", outcome Cancelled.
//  12. Save the outcome: status succeeded and the delivery value. When
//      delivery reports KeyRejected, the entry's errorMessage is "Hyprland did
//      not accept the key: <DeliveryResult::detail>." and the notification
//      shows that detail; for KeyUnconfirmed it is "Hyprland did not confirm
//      the key: <detail>.", for PasteUnconfirmed "Hyprland did not confirm
//      the paste: <detail>." (the notification then tells the user to look at
//      the window before pasting again), and for ClipboardError the detail
//      itself, which is a sentence. Show the final notification.
//      Only after it, and after "Cancelled" in step 11, DeliveryResult::toGuard
//      is watched with guardAgainstLateCopy().
//
// A save that fails in step 9 or 12 changes neither the outcome nor the
// notification; the entry stays as the last good save left it and the next
// run marks it interrupted.
//
// Every exit of run() and retry() after the lock was acquired ends with
// HistoryStore::purgeExpired(config.retentionDays) (when retentionIsKnown()
// says the retention is beyond doubt), Notifier::flush() and the release of
// the lock. A cancellation (CancelToken) is honoured between steps
// and during the request; after the Paste key has been pressed the run
// finishes normally. The clipboard is left as capture.h and delivery.h
// promise on every path.
class Runner {
public:
    explicit Runner(RunnerDeps deps);

    RunOutcome run(const QString &actionName);

    // Repeats a stored operation. Steps 1, 2 and 5 run as in run(): the
    // desktop check, the lock (Busy when a run or another retry is in
    // progress), the API key and the snapshot's model id. The old entry is
    // loaded after the lock is taken; `historyId` empty means the newest
    // entry; an entry that cannot be found or read is a HistoryRead error. An
    // entry whose stage is capture has no source to repeat and is an error.
    // Then steps 7 to 12 on a new entry built from the old one: its action
    // snapshot, source text, window class and title, and retryOf set to its
    // id. The prompt is rebuilt from the snapshot's template and the source
    // text. Delivery is called with allowPaste false, so the result goes to
    // the clipboard only and is never pasted.
    RunOutcome retry(const QString &historyId);

private:
    RunnerDeps m_deps;
};

} // namespace fixer
