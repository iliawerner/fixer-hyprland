#pragma once

#include <QProcessEnvironment>

#include <optional>

#include "config.h"
#include "desktop.h"
#include "keycodes.h"
#include "process.h"

namespace fixer {

// The programs the Hyprland desktop is driven with. Tests name fakes here.
struct HyprlandTools {
    QString hyprctl = "hyprctl";
    QString wlCopy = "wl-copy";
    QString wlPaste = "wl-paste";
};

// Whether this is a Hyprland session with the tools Fixer needs: the
// HYPRLAND_INSTANCE_SIGNATURE variable and hyprctl, wl-copy and wl-paste on
// PATH. Nothing when everything is there; otherwise an error whose message
// says what is missing: Unsupported outside Hyprland (it names the desktop
// that is running), MissingTool when the session is Hyprland and a program is
// not installed.
std::optional<Error> hyprlandSessionProblem(
    const QProcessEnvironment &environment = QProcessEnvironment::systemEnvironment());

// Desktop for Hyprland with the Lua configuration (Omarchy 4 and newer):
// windows and keys through `hyprctl`, the clipboard through wl-clipboard.
//
// Keys. A press is one `hyprctl dispatch` whose Lua expression compares the
// active window's address with the expected one and returns
// hl.dsp.send_key_state(...) only on a match, so the check and the press
// cannot be separated. hyprctl answers "ok" when the key went out. On a
// mismatch the expression yields nothing and hyprctl answers with an error
// containing "expected a dispatcher": that is WindowChanged. Any other error
// answer is Rejected, with the answer as the detail. A hyprctl that does not
// answer in time, or answers nothing, is Unconfirmed: the key may be down, or
// may go down when Hyprland gets to the request. The release is sent without a
// condition, and a second time when hyprctl does not answer "ok" to the first.
// Keys are named by code ("code:54"), see keycodes.h.
//
// Clipboard. Text always travels on stdin. wl-copy is run with its output
// discarded, because it leaves a child behind that owns the selection.
class HyprlandDesktop final : public Desktop {
public:
    HyprlandDesktop(ProcessRunner &runner, const Config &config, HyprlandTools tools = {},
                    const QProcessEnvironment &environment = QProcessEnvironment::systemEnvironment());

    std::optional<Error> unavailableReason() const override;
    // session:    HYPRLAND_INSTANCE_SIGNATURE is set
    // compositor: `hyprctl version -j` answers, with its version; and the Lua
    //             dispatcher API is there, probed with an expression that
    //             dispatches nothing: `hyprctl dispatch '(function() return nil
    //             end)()'` must answer with "expected a dispatcher". Any other
    //             answer means the legacy configuration: a Problem.
    // clipboard:  wl-copy and wl-paste are on PATH, and `wl-copy --help`
    //             lists --sensitive (wl-clipboard 2.2 or newer); a Problem
    //             without it
    // keys:       the key specs in use and where they came from
    QList<DesktopCheck> diagnose() override;
    Result<WindowInfo> activeWindow() override;
    bool isTerminal(const WindowInfo &window) const override;
    KeyPress pressKey(Key key, const QString &windowAddress) override;
    void releaseKey(Key key) override;
    Result<ClipboardContent> readClipboard() override;
    VoidResult writeClipboard(const ClipboardContent &content, ClipboardMark mark) override;
    VoidResult setClipboardText(const QByteArray &utf8, ClipboardMark mark) override;
    Result<ClipboardText> clipboardText() override;
    Result<ClipboardText> primaryText() override;

    // The key specs in use and where they came from, resolved once per
    // process: from the settings when they are not "auto", otherwise from the
    // main keyboard's layouts. `source` is a short phrase for `fixer doctor`
    // ("layout us", "settings", "default: keymap unavailable").
    struct KeySpecs {
        QString copy = "code:54";
        QString paste = "code:55";
        QString source;
    };
    KeySpecs keySpecs();

    // The pieces above, exposed so they can be tested without a process.
    static bool isValidAddress(const QString &address);                       // ^0x[0-9a-fA-F]{1,16}$
    static QString modifiersFor(Key key);                                     // "CTRL" or "CTRL SHIFT"
    static QString pressExpression(const QString &address, const QString &modifiers, const QString &keySpec);
    static QString releaseExpression(const QString &modifiers, const QString &keySpec);
    static KeyPress classifyDispatchReply(const ProcessResult &reply);
    static Result<WindowInfo> parseActiveWindow(const QByteArray &json);
    static Result<KeyboardLayout> parseMainKeyboard(const QByteArray &devicesJson);
    // The type to save a non-text clipboard as, from `wl-paste --list-types`
    // output; empty when text is on offer or nothing is.
    static QString preferredBinaryType(const QStringList &offeredTypes);
    static bool offersText(const QStringList &offeredTypes);

private:
    QString keySpecFor(Key key);

    ProcessRunner &m_runner;
    Config m_config;
    HyprlandTools m_tools;
    QProcessEnvironment m_environment;
    std::optional<KeySpecs> m_keySpecs;
};

} // namespace fixer
