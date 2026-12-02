#pragma once

#include <QByteArray>
#include <QString>

#include "cancel.h"
#include "clock.h"
#include "config.h"
#include "desktop.h"

namespace fixer {

struct CopyOptions {
    int timeoutMs = 400;          // how long the window may take to answer Copy
    int keyHoldMs = timing::keyHoldMs;
    int pollMs = timing::clipboardPollMs;
    int writeTimeoutMs = timing::clipboardWriteMs;

    static CopyOptions fromConfig(const Config &config);
};

// One "confirmed copy": the only way to learn what is selected in another
// application's window on Wayland.
//
//   1. Put a one-time sentinel on the clipboard, marked sensitive, and wait
//      until the clipboard really holds it.
//   2. Press Copy in `window` (TerminalCopy when it is a terminal). The press
//      goes out only if that window is still active.
//   3. Look at the clipboard every pollMs. Release the key once keyHoldMs have
//      passed, or at once when the copy has already arrived.
//   4. Text that is not empty and not the sentinel is what the window copied.
//      Stop after timeoutMs: nothing is selected.
//
// The clipboard is left as the copy left it (the copied text, or the
// sentinel). The caller restores what it saved before. The key is released on
// every path on which it may be down: after every answer to the press except
// "another window is active".
//
// A press the compositor did not confirm (KeyPress::Unconfirmed) is waited on
// like one that went out. When the copy arrives, the key was pressed and the
// copy counts. When nothing arrives, nobody knows whether the key was pressed,
// and "nothing is selected" would be a guess: the status is KeyUnconfirmed
// with the compositor's detail.
struct ConfirmedCopy {
    enum class Status {
        Copied,
        Nothing,        // the window did not answer: no selection
        WindowChanged,  // another window is active; Copy was not sent
        KeyRejected,    // the compositor refused the key, or could not be asked; see detail
        KeyUnconfirmed, // the compositor never confirmed the key and no copy came: nobody knows whether it was pressed; see detail
        ClipboardError, // the sentinel could not be written or read back, or the clipboard could not be read while waiting; see detail
        Cancelled,      // also when the token was already cancelled before the press: nothing is pressed then
    };
    Status status = Status::Nothing;
    QByteArray text;    // Copied: exactly the bytes the window put on the clipboard
    QString detail;
    int elapsedMs = 0;  // from the press to the answer or the timeout
    // The window may have got the key and had not answered when this
    // returned, so its copy may still arrive: after a timeout, a cancellation
    // or a clipboard error during the wait, and after a key the compositor
    // rejected or never confirmed. Whoever puts something on the clipboard
    // next protects it with guardAgainstLateCopy().
    bool lateCopyPossible = false;
};

ConfirmedCopy confirmedCopy(Desktop &desktop, Clock &clock, const CancelToken *cancel, const WindowInfo &window,
                            const CopyOptions &options);

struct CaptureOptions {
    CopyOptions copy;
    int maxInputChars = 20000;
    bool strict = false;          // require the copy to equal the primary selection

    static CaptureOptions fromConfig(const Config &config);
};

// Reads the selection of `window` at the start of a run.
//
// Saves the clipboard, does a confirmed copy, checks that `window` is still
// the active window, applies the strict check and the length limit, and puts
// the saved clipboard back, marked sensitive, before returning. That restore
// happens on every path, success included, so between capture and delivery the
// clipboard holds what the user had there. A sentinel found as the "previous"
// content is the leftover of a killed run and is restored as an empty
// clipboard instead. A restore that fails does not change the status.
struct CaptureResult {
    enum class Status {
        Captured,
        NoSelection,
        WindowChanged,
        KeyRejected,
        KeyUnconfirmed, // as ConfirmedCopy::Status::KeyUnconfirmed
        TooLong,        // detail: the number of characters
        StrictMismatch,
        ClipboardError,
        Cancelled,
    };
    Status status = Status::NoSelection;
    QByteArray text;    // Captured: UTF-8
    QString detail;
    int elapsedMs = 0;
    // What was put back on the clipboard before returning (the saved content,
    // or an empty clipboard for a leftover sentinel). Meaningful for every
    // status except a ClipboardError from the very first read.
    ClipboardContent restored;
    // ConfirmedCopy::lateCopyPossible of the copy this capture made: the
    // window may still put its copy over `restored`.
    bool lateCopyPossible = false;
};

CaptureResult captureSelection(Desktop &desktop, Clock &clock, const CancelToken *cancel, const WindowInfo &window,
                               const CaptureOptions &options);

// A window that was asked to copy and had not answered (lateCopyPossible) may
// still answer a moment later, and its late copy would replace what Fixer has
// just put on the clipboard: the user's own content after a capture that ended
// the run, or the result left for a manual paste after a verification copy
// that did not come.
//
// This watches the clipboard for `graceMs` (looking every `pollMs`, through the
// Clock). The first time it shows text that is not empty, not a sentinel and
// not `expected`, `expected` is written back with `mark` and the watch ends.
// Returns true when it had to write. It does not look at the cancel token: it
// only ever puts back what was already there.
bool guardAgainstLateCopy(Desktop &desktop, Clock &clock, const ClipboardContent &expected, ClipboardMark mark,
                          int graceMs = timing::lateCopyGraceMs, int pollMs = timing::clipboardPollMs);

} // namespace fixer
