#pragma once

#include <QByteArray>
#include <QList>
#include <QString>
#include <QStringList>

#include <optional>

#include "result.h"

namespace fixer {

// The window that had the focus when a run started. Fixer never asks for
// another window and never changes the focus; it only checks that this one is
// still the active one before it presses a key.
struct WindowInfo {
    QString address;      // "0x55e428008a70", exactly as the compositor prints it
    QString windowClass;
    QString title;        // private: goes to history, never to a log or a notification
    QStringList tags;     // without the trailing '*' of dynamic tags

    bool isValid() const { return !address.isEmpty(); }
};

// The four key combinations Fixer ever sends.
enum class Key {
    Copy,          // Ctrl+C
    TerminalCopy,  // Ctrl+Shift+C
    Paste,         // Ctrl+V
    TerminalPaste, // Ctrl+Shift+V, only with paste_in_terminals
};

struct KeyPress {
    enum class Status {
        Sent,          // the compositor accepted the press for the expected window
        WindowChanged, // another window is active now; nothing was sent
        Rejected,      // the compositor refused the key, or could not be asked; `detail` has its answer
        Unconfirmed,   // the compositor was asked and gave no clear answer: the key may be down; `detail` says what happened
    };
    Status status = Status::Rejected;
    QString detail;
};

// Sensitive content is hidden from clipboard managers: the sentinel, the
// result while it is being pasted, and the restored previous content.
enum class ClipboardMark { Plain, Sensitive };

// What the clipboard held, kept in memory only, so it can be put back.
struct ClipboardContent {
    enum class Kind { Empty, Text, Other };
    Kind kind = Kind::Empty;
    QString mimeType;     // Other: the type the data was read as
    QByteArray data;      // Text: UTF-8 exactly as it was read
};

struct ClipboardText {
    bool hasText = false; // false: the clipboard is empty or offers no text
    QByteArray text;      // UTF-8, no newline added
};

// How serious a line of `fixer doctor` is.
enum class CheckLevel {
    Ok,
    Warning, // works, but something is worth knowing
    Problem, // Fixer cannot work until this is fixed
};

// One finding about the desktop, for `fixer doctor`.
struct DesktopCheck {
    QString id;       // "session", "compositor", "clipboard", "keys"
    CheckLevel level = CheckLevel::Ok;
    QString message;  // what was found, one English sentence
    QString hint;     // what to do about it; empty when nothing
};

// Everything Fixer needs from the desktop, and the only place that knows which
// desktop it is. Version 1 has one implementation, for Hyprland; support for
// another desktop is another implementation of this class (see CONTRIBUTING).
//
// Every method is synchronous and bounded by a timeout. None changes the
// focus. A key press is a pair: pressKey() checks the window and presses in
// one step, releaseKey() releases unconditionally so no key stays down.
class Desktop {
public:
    virtual ~Desktop() = default;

    // Why Fixer cannot work in this session, or nothing when it can. The code
    // is Unsupported when this is not a session of this desktop at all, and
    // MissingTool when the session is right but a program is not installed:
    // only in the second case can a notification still be shown.
    virtual std::optional<Error> unavailableReason() const = 0;

    // What `fixer doctor` reports about the desktop: the session, the
    // compositor and its version, the clipboard tools, the key codes in use.
    // Read-only: it presses no key and leaves the clipboard alone. The doctor
    // knows nothing about any desktop beyond this list.
    virtual QList<DesktopCheck> diagnose() = 0;

    // The active window. An Error with NoActiveWindow when there is none.
    virtual Result<WindowInfo> activeWindow() = 0;
    virtual bool isTerminal(const WindowInfo &window) const = 0;

    // Presses `key` only if `windowAddress` is still the active window; the
    // check and the press are one atomic step in the compositor. WindowChanged
    // proves nothing was pressed. After every other answer the caller releases
    // the key: Unconfirmed says outright that it may be down, and a release
    // after Rejected costs nothing should that answer ever be wrong. For the
    // same reason a window may still act on a key after anything but
    // WindowChanged.
    virtual KeyPress pressKey(Key key, const QString &windowAddress) = 0;
    // Releases unconditionally; harmless when the key is not down. An
    // implementation tries again once when the release is not confirmed.
    virtual void releaseKey(Key key) = 0;

    // The clipboard as it is, to be put back later with writeClipboard().
    virtual Result<ClipboardContent> readClipboard() = 0;
    virtual VoidResult writeClipboard(const ClipboardContent &content, ClipboardMark mark) = 0;

    virtual VoidResult setClipboardText(const QByteArray &utf8, ClipboardMark mark) = 0;
    virtual Result<ClipboardText> clipboardText() = 0;
    // The primary selection, for strict_selection.
    virtual Result<ClipboardText> primaryText() = 0;
};

} // namespace fixer
