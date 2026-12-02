#include "delivery.h"

#include <algorithm>

#include "log.h"
#include "textutil.h"

namespace fixer {

namespace {

// The message of a desktop error and its technical detail in one line. Desktop
// errors are already safe to show (rule 2); singleLine() keeps a tool's answer
// from spreading over several lines.
QString describe(const Error &error) {
    const QString text = error.detail.isEmpty() ? error.message : error.message + " (" + error.detail + ")";
    return singleLine(text, 300);
}

bool isCancelled(const CancelToken *cancel) {
    return cancel && cancel->isCancelled();
}

DeliveryResult outcome(DeliveryOutcome where, DeliveryReason reason, const QString &detail = {}) {
    DeliveryResult result;
    result.outcome = where;
    result.reason = reason;
    result.detail = detail;
    return result;
}

// Every failed check ends here: nothing is pressed and the result stays on the
// clipboard without the sensitive mark, so a clipboard manager keeps it for the
// user. It replaces whatever was there on purpose, so the saved content is not
// put back. When even this write fails, the result exists only in history.
DeliveryResult leaveForUser(Desktop &desktop, const QByteArray &result, DeliveryReason reason,
                            const QString &detail = {}) {
    const VoidResult written = desktop.setClipboardText(result, ClipboardMark::Plain);
    if (!written.ok())
        return outcome(DeliveryOutcome::HistoryOnly, DeliveryReason::ClipboardError, describe(written.error()));
    return outcome(DeliveryOutcome::Copied, reason, detail);
}

// A sentinel found as the "previous" clipboard is the leftover of a killed run
// and goes back as an empty clipboard, as capture does.
ClipboardContent contentToRestore(const ClipboardContent &saved) {
    if (saved.kind == ClipboardContent::Kind::Text && isSentinel(saved.data))
        return ClipboardContent{};
    return saved;
}

bool restoreSaved(Desktop &desktop, const ClipboardContent &saved) {
    return desktop.writeClipboard(contentToRestore(saved), ClipboardMark::Sensitive).ok();
}

// A cancellation before the press: the user's clipboard goes back and the
// result stays in history only; the runner records the run as cancelled.
DeliveryResult cancelled(Desktop &desktop, const ClipboardContent &saved) {
    restoreSaved(desktop, saved);
    return outcome(DeliveryOutcome::HistoryOnly, DeliveryReason::Cancelled);
}

// The result is on the clipboard already: placeForPaste() saw it there,
// marked sensitive. Writing it again without the mark only lets a clipboard
// manager keep it. If that write fails, the result is still where the user is
// told it is, so the outcome does not change.
DeliveryResult leavePlaced(Desktop &desktop, const QByteArray &result, DeliveryReason reason,
                           const QString &detail = {}) {
    const VoidResult unmarked = desktop.setClipboardText(result, ClipboardMark::Plain);
    if (!unmarked.ok())
        debugStep("delivery: the result stays on the clipboard with its sensitive mark");
    return outcome(DeliveryOutcome::Copied, reason, detail);
}

bool clipboardHolds(Desktop &desktop, const QByteArray &text) {
    const Result<ClipboardText> current = desktop.clipboardText();
    return current.ok() && current.value().hasText && current.value().text == text;
}

// Writes the result marked sensitive and reads until the clipboard shows it:
// Paste pressed before wl-copy owns the selection would paste the old content.
std::optional<QString> placeForPaste(Desktop &desktop, Clock &clock, const QByteArray &result,
                                     const CopyOptions &options) {
    const VoidResult written = desktop.setClipboardText(result, ClipboardMark::Sensitive);
    if (!written.ok())
        return describe(written.error());
    const qint64 start = clock.elapsedMs();
    while (true) {
        const Result<ClipboardText> current = desktop.clipboardText();
        if (!current.ok())
            return describe(current.error());
        if (current.value().hasText && current.value().text == result)
            return std::nullopt;
        const qint64 waited = clock.elapsedMs() - start;
        if (waited >= options.writeTimeoutMs)
            return QString("The clipboard did not show the result within %1 ms.").arg(options.writeTimeoutMs);
        clock.sleepMs(int(std::min<qint64>(std::max(options.pollMs, 1), options.writeTimeoutMs - waited)));
    }
}

// The result as clipboard content, for the guard against a late copy.
ClipboardContent asText(const QByteArray &text) {
    ClipboardContent content;
    content.kind = ClipboardContent::Kind::Text;
    content.data = text;
    return content;
}

// How delivery ends after a verification copy that did not return the source text.
DeliveryResult verificationFailure(Desktop &desktop, const ConfirmedCopy &copy, const QByteArray &result,
                                   const ClipboardContent &saved) {
    switch (copy.status) {
    case ConfirmedCopy::Status::Copied:
        return leaveForUser(desktop, result, DeliveryReason::SelectionChanged);
    case ConfirmedCopy::Status::Nothing:
        return leaveForUser(desktop, result, DeliveryReason::SelectionGone);
    case ConfirmedCopy::Status::WindowChanged:
        return leaveForUser(desktop, result, DeliveryReason::WindowChanged);
    case ConfirmedCopy::Status::KeyRejected:
        return leaveForUser(desktop, result, DeliveryReason::KeyRejected, copy.detail);
    case ConfirmedCopy::Status::KeyUnconfirmed:
        return leaveForUser(desktop, result, DeliveryReason::KeyUnconfirmed, copy.detail);
    case ConfirmedCopy::Status::ClipboardError:
        return leaveForUser(desktop, result, DeliveryReason::ClipboardError, copy.detail);
    case ConfirmedCopy::Status::Cancelled:
        return cancelled(desktop, saved);
    }
    return leaveForUser(desktop, result, DeliveryReason::ClipboardError, "Unexpected copy status.");
}

// The reason a verification copy that did not return the source text gives.
// Copied with the same text is the only answer that lets the paste go on.
std::optional<DeliveryResult> judgeVerification(Desktop &desktop, const ConfirmedCopy &copy,
                                                const QByteArray &sourceText, const QByteArray &result,
                                                const ClipboardContent &saved) {
    if (copy.status == ConfirmedCopy::Status::Copied && copy.text == sourceText)
        return std::nullopt;
    DeliveryResult stopped = verificationFailure(desktop, copy, result, saved);
    // The window may have got the key and had not answered. Should it answer
    // later, its copy must not take the place of what was just put on the
    // clipboard: the result the user is told to paste by hand, or their own
    // content after a cancellation. The caller watches for it once the user
    // has been told.
    if (copy.lateCopyPossible) {
        if (stopped.reason == DeliveryReason::Cancelled) {
            stopped.toGuard = contentToRestore(saved);
            stopped.guardMark = ClipboardMark::Sensitive;
        } else if (stopped.outcome == DeliveryOutcome::Copied) {
            stopped.toGuard = asText(result);
            stopped.guardMark = ClipboardMark::Plain;
        }
    }
    return stopped;
}

// Step 5, after a Paste that went out. The result is restored over only while
// the clipboard still holds it: anything else is the user's own new copy.
DeliveryResult finishPaste(Desktop &desktop, Clock &clock, Key key, const QByteArray &result,
                           const ClipboardContent &saved, const DeliveryOptions &options) {
    clock.sleepMs(options.copy.keyHoldMs);
    desktop.releaseKey(key);
    clock.sleepMs(options.pasteSettleMs);

    DeliveryResult delivered = outcome(DeliveryOutcome::PasteSent, DeliveryReason::None);
    if (!clipboardHolds(desktop, result))
        return delivered;
    if (options.keepResultInClipboard) {
        // Rewritten without the mark so that a clipboard manager keeps it.
        const VoidResult written = desktop.setClipboardText(result, ClipboardMark::Plain);
        if (!written.ok())
            delivered.detail = describe(written.error());
        return delivered;
    }
    delivered.clipboardRestored = restoreSaved(desktop, saved);
    return delivered;
}

// Steps 1 to 5, once pasting is allowed and the window checks have passed.
DeliveryResult pasteInto(Desktop &desktop, Clock &clock, const CancelToken *cancel, const WindowInfo &window,
                         bool terminal, const std::optional<QByteArray> &sourceText, const QByteArray &result,
                         const DeliveryOptions &options) {
    const Result<ClipboardContent> readBack = desktop.readClipboard();
    if (!readBack.ok())
        return leaveForUser(desktop, result, DeliveryReason::ClipboardError, describe(readBack.error()));
    const ClipboardContent &saved = readBack.value();

    if (sourceText && options.verifySelection) {
        const ConfirmedCopy copy = confirmedCopy(desktop, clock, cancel, window, options.copy);
        if (const std::optional<DeliveryResult> stop = judgeVerification(desktop, copy, *sourceText, result, saved))
            return *stop;
    }
    if (isCancelled(cancel))
        return cancelled(desktop, saved);

    if (const std::optional<QString> problem = placeForPaste(desktop, clock, result, options.copy))
        return leaveForUser(desktop, result, DeliveryReason::ClipboardError, *problem);
    // The last moment a cancellation still keeps the key from going out.
    if (isCancelled(cancel))
        return cancelled(desktop, saved);

    const Key key = terminal ? Key::TerminalPaste : Key::Paste;
    const KeyPress press = desktop.pressKey(key, window.address);
    switch (press.status) {
    case KeyPress::Status::Sent:
        break;
    case KeyPress::Status::WindowChanged:
        return leavePlaced(desktop, result, DeliveryReason::WindowChanged);
    case KeyPress::Status::Rejected:
        // Released all the same, as in the confirmed copy.
        desktop.releaseKey(key);
        return leavePlaced(desktop, result, DeliveryReason::KeyRejected, singleLine(press.detail, 300));
    case KeyPress::Status::Unconfirmed:
        // Nobody can say whether the window got the key. It is released, and
        // the result stays on the clipboard: there for a paste by hand if the
        // window did not get it, and there for the window if the compositor
        // only gets to the press now. The user is told to look first.
        desktop.releaseKey(key);
        return leavePlaced(desktop, result, DeliveryReason::PasteUnconfirmed, singleLine(press.detail, 300));
    }
    return finishPaste(desktop, clock, key, result, saved, options);
}

} // namespace

DeliveryOptions DeliveryOptions::fromConfig(const Config &config) {
    DeliveryOptions options;
    options.allowPaste = true;
    options.verifySelection = config.verifySelection;
    options.pasteInTerminals = config.pasteInTerminals;
    options.keepResultInClipboard = config.keepResultInClipboard;
    options.pasteSettleMs = config.pasteSettleMs;
    options.copy = CopyOptions::fromConfig(config);
    return options;
}

DeliveryResult deliverResult(Desktop &desktop, Clock &clock, const CancelToken *cancel, const WindowInfo &window,
                             const std::optional<QByteArray> &sourceText, const QByteArray &result,
                             const DeliveryOptions &options) {
    if (!options.allowPaste)
        return leaveForUser(desktop, result, DeliveryReason::CopyOnly);
    // Nothing has been saved or written yet, so there is nothing to put back.
    if (isCancelled(cancel))
        return outcome(DeliveryOutcome::HistoryOnly, DeliveryReason::Cancelled);

    const Result<WindowInfo> active = desktop.activeWindow();
    if (!active.ok() || active.value().address != window.address)
        return leaveForUser(desktop, result, DeliveryReason::WindowChanged);
    const bool terminal = desktop.isTerminal(window);
    if (terminal && !options.pasteInTerminals)
        return leaveForUser(desktop, result, DeliveryReason::Terminal);

    const DeliveryResult delivered = pasteInto(desktop, clock, cancel, window, terminal, sourceText, result, options);
    if (debugEnabled())
        debugStep(QString("delivery: outcome %1, reason %2, restored %3")
                      .arg(deliveryOutcomeName(delivered.outcome))
                      .arg(int(delivered.reason))
                      .arg(delivered.clipboardRestored ? 1 : 0));
    return delivered;
}

} // namespace fixer
