#pragma once

#include <QByteArray>
#include <QString>

#include <optional>

#include "cancel.h"
#include "capture.h"
#include "clock.h"
#include "config.h"
#include "desktop.h"
#include "types.h"

namespace fixer {

// Why the result was not pasted.
enum class DeliveryReason {
    None,
    CopyOnly,         // the caller asked for the clipboard only (`fixer retry`)
    WindowChanged,
    Terminal,
    SelectionChanged, // the window now has other text selected
    SelectionGone,    // the window has nothing selected any more
    KeyRejected,
    KeyUnconfirmed,   // the key of the verification copy was never confirmed and no copy came; nothing was pasted
    PasteUnconfirmed, // Paste was sent and the compositor gave no clear answer: the text may or may not be in the window
    ClipboardError,
    Cancelled,
};

struct DeliveryOptions {
    bool allowPaste = true;
    bool verifySelection = true;
    bool pasteInTerminals = false;
    bool keepResultInClipboard = false;
    int pasteSettleMs = 500;
    CopyOptions copy;

    static DeliveryOptions fromConfig(const Config &config);
};

struct DeliveryResult {
    DeliveryOutcome outcome = DeliveryOutcome::HistoryOnly;
    DeliveryReason reason = DeliveryReason::None;
    QString detail;                 // KeyRejected, KeyUnconfirmed, PasteUnconfirmed, ClipboardError: the technical cause
    bool clipboardRestored = false; // PasteSent: the previous clipboard was put back
    // Set when the window may still answer the verification copy
    // (ConfirmedCopy::lateCopyPossible): what delivery has just put on the
    // clipboard and how it is marked, for the caller to protect with
    // guardAgainstLateCopy() once it has told the user. Delivery itself never
    // waits for it.
    std::optional<ClipboardContent> toGuard;
    ClipboardMark guardMark = ClipboardMark::Plain;
};

// Puts `result` where the user expects it.
//
// It is pasted only when all of this holds: pasting is allowed; `window` is
// still the active window; it is not a terminal (unless paste_in_terminals);
// and, when the run had a source text and verify_selection is on, a confirmed
// copy returns exactly `sourceText` again. The last check sees a changed tab,
// field or selection as long as the selected text differs; it cannot tell two
// places apart that hold the same text.
//
// The order, when pasting is allowed and the window checks pass:
//
//   1. Save the clipboard with readClipboard(), before the first clipboard
//      write of this function (the verification copy, when there is one). If
//      it cannot be read, nothing is pressed and `result` is left on the
//      clipboard (Copied, ClipboardError).
//   2. The verification copy, when one is due.
//   3. Put `result` on the clipboard marked sensitive and read it back until
//      the clipboard shows it.
//   4. Press Paste with the window check, hold, release.
//   5. Wait pasteSettleMs. If the clipboard no longer holds `result`, the user
//      copied something meanwhile and it is left alone. Otherwise put the
//      saved clipboard back, marked sensitive (a leftover sentinel is put back
//      as an empty clipboard, as in capture); with keep_result_in_clipboard
//      the result stays instead, rewritten without the mark.
//
// In every case where a check fails, nothing is pressed: `result` is left on
// the clipboard without the sensitive mark, so a clipboard manager keeps it,
// and the reason says why (HistoryOnly when even that write fails). When the
// verification copy did not come although the window may have got the key
// (ConfirmedCopy::lateCopyPossible: a timeout, a rejected or unconfirmed key,
// a clipboard error during the wait), the window may still answer late and
// replace what was just put on the clipboard. DeliveryResult::toGuard then
// names that content (`result`, or the saved content after a cancellation)
// and the caller guards it after it has told the user.
//
// Once `result` has been placed for the paste (step 3) it is on the clipboard
// whatever happens next. A Paste press that is refused because the window
// changed, rejected or not confirmed leaves it there; the write that only
// removes the sensitive mark may fail without changing the outcome, which
// stays Copied with that reason. A rejected or unconfirmed press is followed
// by a release, like a Copy press. After an unconfirmed one the reason is
// PasteUnconfirmed, because nobody can say whether the window got the key. A
// cancellation seen at any point before the press, the verification copy
// included, puts the saved clipboard back and returns HistoryOnly with reason
// Cancelled; the runner stores that as a cancelled run, not as historyOnly. A
// cancellation seen before the clipboard was saved returns the same without
// touching anything. After the press the function always runs to its end.
DeliveryResult deliverResult(Desktop &desktop, Clock &clock, const CancelToken *cancel, const WindowInfo &window,
                             const std::optional<QByteArray> &sourceText, const QByteArray &result,
                             const DeliveryOptions &options);

} // namespace fixer
