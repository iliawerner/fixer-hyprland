#include <QFile>
#include <QFileInfo>
#include <QProcessEnvironment>
#include <QTemporaryDir>
#include <QtTest>

#include "config.h"
#include "fakes.h"
#include "hyprland.h"
#include "keycodes.h"
#include "process.h"

using namespace fixer;
using namespace fixer::test;

namespace {

// Paths that never exist: the runner is a fake, so nothing is started.
const QString fakeHyprctl = "/fixer-test/bin/hyprctl";
const QString fakeWlCopy = "/fixer-test/bin/wl-copy";
const QString fakeWlPaste = "/fixer-test/bin/wl-paste";

const QString sampleAddress = "0x55e428008a70";
const QByteArray privateText = "Private selection, do not leak";

// Copied character for character from "The desktop protocol" in ARCHITECTURE.md.
const QString documentedPress =
    "(function() local w = hl.get_active_window(); if w and tostring(w.address) == \"0x55e428008a70\" then "
    "return hl.dsp.send_key_state({ mods = \"CTRL\", key = \"code:54\", state = \"down\" }) end end)()";
const QString documentedRelease = "hl.dsp.send_key_state({ mods = \"CTRL\", key = \"code:54\", state = \"up\" })";

// A virtual keyboard listed first, the main one (Dvorak) in the middle, and a
// third one last, so "the main entry" and "the last entry" differ.
const QByteArray devicesJson = R"json({
  "mice": [],
  "keyboards": [
    {"address": "0x1", "name": "virtual-keyboard", "rules": "", "model": "", "layout": "us",
     "variant": "", "options": "", "active_keymap": "English (US)", "main": false},
    {"address": "0x2", "name": "at-translated-set-2-keyboard", "rules": "evdev", "model": "pc105",
     "layout": "us", "variant": "dvorak", "options": "grp:alt_shift_toggle",
     "active_keymap": "English (Dvorak)", "main": true},
    {"address": "0x3", "name": "usb-keyboard", "rules": "", "model": "", "layout": "de",
     "variant": "nodeadkeys", "options": "", "active_keymap": "German", "main": false}
  ]
})json";

const QByteArray versionJson = R"({"branch": "main", "commit": "abc", "version": "0.56.2", "tag": "v0.56.2"})";
const QByteArray wlCopyHelp =
    "Usage:\n\twl-copy [options] text to copy\n\n"
    "  -o, --paste-once\n  -f, --foreground\n  -c, --clear\n  -s, --sensitive\n  -t, --type mime/type\n";
const QByteArray oldWlCopyHelp =
    "Usage:\n\twl-copy [options] text to copy\n\n  -o, --paste-once\n  -f, --foreground\n  -c, --clear\n";

QString nameOf(const QString &program) { return QFileInfo(program).fileName(); }

HyprlandTools fakeTools() { return HyprlandTools{fakeHyprctl, fakeWlCopy, fakeWlPaste}; }

QProcessEnvironment hyprlandEnvironment() {
    QProcessEnvironment environment;
    environment.insert("HYPRLAND_INSTANCE_SIGNATURE", "test_signature_0001");
    environment.insert("XDG_CURRENT_DESKTOP", "Hyprland");
    return environment;
}

// Settings with fixed keys, so a test of a press does not also ask for the
// keyboards.
Config fixedKeys(const QString &copy = "code:54", const QString &paste = "code:55") {
    Config config;
    config.copyKey = copy;
    config.pasteKey = paste;
    return config;
}

ProcessResult processTimedOut() {
    ProcessResult result;
    result.started = true;
    result.timedOut = true;
    return result;
}

bool isDevicesCall(const QString &program, const QStringList &arguments) {
    return nameOf(program) == "hyprctl" && arguments == QStringList{"devices", "-j"};
}

int devicesCalls(const FakeProcessRunner &runner) {
    int count = 0;
    for (const FakeProcessRunner::Call &call : runner.calls)
        if (isDevicesCall(call.program, call.arguments))
            ++count;
    return count;
}

// A desktop where everything answers as on a current Omarchy.
ProcessResult healthyAnswer(const ProcessSpec &spec) {
    const QString name = nameOf(spec.program);
    if (name == "hyprctl" && spec.arguments == QStringList{"version", "-j"})
        return processOk(versionJson);
    if (name == "hyprctl" && spec.arguments.value(0) == "dispatch")
        return processFailed(7, "error: dispatch: expected a dispatcher\n");
    if (isDevicesCall(spec.program, spec.arguments))
        return processOk(devicesJson);
    if (name == "wl-copy" && spec.arguments == QStringList{"--help"})
        return processOk(wlCopyHelp);
    return processMissing();
}

// Real executable files, for the checks that look whether a tool is installed.
class ToolDirectory {
public:
    explicit ToolDirectory(const QStringList &present = {"hyprctl", "wl-copy", "wl-paste"}) {
        for (const QString &name : present) {
            QFile file(path(name));
            if (file.open(QIODevice::WriteOnly)) {
                file.write("#!/bin/sh\nexit 0\n");
                file.close();
            }
            file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        }
    }

    QString path(const QString &name) const { return m_dir.path() + "/" + name; }
    QString directory() const { return m_dir.path(); }
    HyprlandTools tools() const { return HyprlandTools{path("hyprctl"), path("wl-copy"), path("wl-paste")}; }

private:
    QTemporaryDir m_dir;
};

DesktopCheck checkWithId(const QList<DesktopCheck> &checks, const QString &id) {
    for (const DesktopCheck &check : checks)
        if (check.id == id)
            return check;
    return DesktopCheck{"missing:" + id, CheckLevel::Problem, {}, {}};
}

ClipboardContent contentOf(ClipboardContent::Kind kind, const QByteArray &data, const QString &mimeType = {}) {
    ClipboardContent content;
    content.kind = kind;
    content.data = data;
    content.mimeType = mimeType;
    return content;
}

} // namespace

class HyprlandTests : public QObject {
    Q_OBJECT

private slots:
    // ---- Session ----------------------------------------------------------

    void sessionProblemNamesTheRunningDesktopOutsideHyprland() {
        QProcessEnvironment environment;
        environment.insert("XDG_CURRENT_DESKTOP", "GNOME");
        const std::optional<Error> problem = hyprlandSessionProblem(environment);
        QVERIFY(problem.has_value());
        QCOMPARE(problem->code, ErrorCode::Unsupported);
        QCOMPARE(problem->message, QString("Fixer works only on Hyprland. This session is \"GNOME\"."));
    }

    void sessionProblemSaysUnknownWithoutADesktopVariable() {
        const std::optional<Error> problem = hyprlandSessionProblem(QProcessEnvironment());
        QVERIFY(problem.has_value());
        QCOMPARE(problem->message, QString("Fixer works only on Hyprland. This session is \"unknown\"."));
    }

    void sessionProblemNamesEveryToolMissingFromPath() {
        ToolDirectory empty({});
        QProcessEnvironment environment = hyprlandEnvironment();
        environment.insert("PATH", empty.directory());
        const std::optional<Error> problem = hyprlandSessionProblem(environment);
        QVERIFY(problem.has_value());
        QCOMPARE(problem->code, ErrorCode::MissingTool);
        QVERIFY2(problem->message.contains("Not installed: hyprctl, wl-copy, wl-paste."),
                 qPrintable(problem->message));
        QVERIFY(problem->message.contains("Hyprland"));
        QVERIFY(problem->message.endsWith('.'));
    }

    void sessionProblemNamesOnlyTheMissingTools() {
        ToolDirectory onlyHyprctl({"hyprctl"});
        QProcessEnvironment environment = hyprlandEnvironment();
        environment.insert("PATH", onlyHyprctl.directory());
        const std::optional<Error> problem = hyprlandSessionProblem(environment);
        QVERIFY(problem.has_value());
        QVERIFY2(problem->message.contains("Not installed: wl-copy, wl-paste."), qPrintable(problem->message));
        QVERIFY(!problem->message.contains("hyprctl"));
    }

    void sessionProblemIsNothingWhenEverythingIsThere() {
        ToolDirectory tools;
        QProcessEnvironment environment = hyprlandEnvironment();
        environment.insert("PATH", "/fixer-test/nowhere:" + tools.directory());
        QVERIFY(!hyprlandSessionProblem(environment).has_value());
    }

    void unavailableReasonLooksAtToolsGivenByPath() {
        FakeProcessRunner runner;
        ToolDirectory all;
        HyprlandDesktop complete(runner, Config{}, all.tools(), hyprlandEnvironment());
        QVERIFY(!complete.unavailableReason().has_value());

        ToolDirectory noPaste({"hyprctl", "wl-copy"});
        HyprlandDesktop incomplete(runner, Config{}, noPaste.tools(), hyprlandEnvironment());
        const std::optional<Error> problem = incomplete.unavailableReason();
        QVERIFY(problem.has_value());
        QCOMPARE(problem->code, ErrorCode::MissingTool);
        QVERIFY2(problem->message.contains("Not installed: wl-paste."), qPrintable(problem->message));
        QVERIFY(runner.calls.isEmpty());
    }

    void unavailableReasonOutsideHyprlandComesFirst() {
        FakeProcessRunner runner;
        ToolDirectory all;
        QProcessEnvironment environment;
        environment.insert("XDG_CURRENT_DESKTOP", "KDE");
        HyprlandDesktop desktop(runner, Config{}, all.tools(), environment);
        const std::optional<Error> problem = desktop.unavailableReason();
        QVERIFY(problem.has_value());
        QCOMPARE(problem->message, QString("Fixer works only on Hyprland. This session is \"KDE\"."));
    }

    // ---- Window -----------------------------------------------------------

    void activeWindowAsksHyprctlAndReadsTheWindow() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &) {
            return processOk(R"({"address": "0x55e428008a70", "class": "kitty", "title": "A private title",
                                 "tags": ["terminal", "pinned*"], "pid": 42})");
        };
        HyprlandDesktop desktop(runner, Config{}, fakeTools(), hyprlandEnvironment());
        const Result<WindowInfo> window = desktop.activeWindow();
        QVERIFY(window.ok());
        QCOMPARE(window.value().address, sampleAddress);
        QCOMPARE(window.value().windowClass, QString("kitty"));
        QCOMPARE(window.value().title, QString("A private title"));
        QCOMPARE(window.value().tags, (QStringList{"terminal", "pinned"}));
        QCOMPARE(runner.calls.size(), 1);
        QCOMPARE(runner.calls[0].program, fakeHyprctl);
        QCOMPARE(runner.calls[0].arguments, (QStringList{"activewindow", "-j"}));
    }

    void activeWindowWithoutAWindowIsNoActiveWindow() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &) { return processOk("{}\n"); };
        HyprlandDesktop desktop(runner, Config{}, fakeTools(), hyprlandEnvironment());
        const Result<WindowInfo> window = desktop.activeWindow();
        QVERIFY(!window.ok());
        QCOMPARE(window.error().code, ErrorCode::NoActiveWindow);
        QCOMPARE(window.error().message, QString("There is no active window."));
    }

    void activeWindowWhenHyprctlFailsIsUnsupported() {
        const QList<ProcessResult> failures{processMissing(), processTimedOut(),
                                            processFailed(1, "HYPRLAND_INSTANCE_SIGNATURE was not set!\n")};
        for (const ProcessResult &failure : failures) {
            FakeProcessRunner runner;
            runner.handler = [failure](const ProcessSpec &) { return failure; };
            HyprlandDesktop desktop(runner, Config{}, fakeTools(), hyprlandEnvironment());
            const Result<WindowInfo> window = desktop.activeWindow();
            QVERIFY(!window.ok());
            QCOMPARE(window.error().code, ErrorCode::Unsupported);
            QVERIFY(window.error().message.endsWith('.'));
            QVERIFY(!window.error().detail.isEmpty());
        }
    }

    void parseActiveWindowStripsTheDynamicTagMarker() {
        const Result<WindowInfo> window = HyprlandDesktop::parseActiveWindow(
            R"({"address": "0xabc", "class": "Alacritty", "title": "t", "tags": ["terminal*", "work", "a*"]})");
        QVERIFY(window.ok());
        QCOMPARE(window.value().tags, (QStringList{"terminal", "work", "a"}));
    }

    void parseActiveWindowWithoutAddressIsNoActiveWindow() {
        const Result<WindowInfo> window =
            HyprlandDesktop::parseActiveWindow(R"({"class": "chromium", "title": "t", "tags": []})");
        QVERIFY(!window.ok());
        QCOMPARE(window.error().code, ErrorCode::NoActiveWindow);
    }

    void parseActiveWindowGarbageIsNoActiveWindow() {
        for (const QByteArray &garbage : {QByteArray("Invalid"), QByteArray(""), QByteArray("[1, 2]"),
                                          QByteArray("{\"address\": 5}"), QByteArray("{\"address\": \"0x1\"")}) {
            const Result<WindowInfo> window = HyprlandDesktop::parseActiveWindow(garbage);
            QVERIFY2(!window.ok(), garbage.constData());
            QCOMPARE(window.error().code, ErrorCode::NoActiveWindow);
            QCOMPARE(window.error().message, QString("There is no active window."));
        }
    }

    void isTerminalByTag() {
        FakeProcessRunner runner;
        HyprlandDesktop desktop(runner, Config{}, fakeTools(), hyprlandEnvironment());
        QVERIFY(desktop.isTerminal(WindowInfo{"0x1", "some-unknown-app", "t", {"terminal"}}));
    }

    void isTerminalByClassIgnoringCase() {
        FakeProcessRunner runner;
        HyprlandDesktop defaults(runner, Config{}, fakeTools(), hyprlandEnvironment());
        QVERIFY(defaults.isTerminal(WindowInfo{"0x1", "ALACRITTY", "t", {}}));
        QVERIFY(defaults.isTerminal(WindowInfo{"0x1", "kitty", "t", {}}));
        QVERIFY(!defaults.isTerminal(WindowInfo{"0x1", "chromium", "t", {"browser"}}));

        Config config;
        config.terminalClasses = {"MyTerm"};
        HyprlandDesktop custom(runner, config, fakeTools(), hyprlandEnvironment());
        QVERIFY(custom.isTerminal(WindowInfo{"0x1", "myterm", "t", {}}));
        QVERIFY(!custom.isTerminal(WindowInfo{"0x1", "kitty", "t", {}}));
        QVERIFY(!custom.isTerminal(WindowInfo{"0x1", "myterminal", "t", {}}));
    }

    // ---- Keys: the pieces ---------------------------------------------------

    void isValidAddressAcceptsOnlyAHexAddress() {
        QVERIFY(HyprlandDesktop::isValidAddress(sampleAddress));
        QVERIFY(HyprlandDesktop::isValidAddress("0xABCDEF0123456789"));
        QVERIFY(HyprlandDesktop::isValidAddress("0x1"));
        QVERIFY(!HyprlandDesktop::isValidAddress(""));
        QVERIFY(!HyprlandDesktop::isValidAddress("0x"));
        QVERIFY(!HyprlandDesktop::isValidAddress("55e428008a70"));
        QVERIFY(!HyprlandDesktop::isValidAddress("0x12345678901234567"));
        QVERIFY(!HyprlandDesktop::isValidAddress("0x55e4g"));
        QVERIFY(!HyprlandDesktop::isValidAddress("0x55e4\n"));
        QVERIFY(!HyprlandDesktop::isValidAddress("0x55e4\" then os.exit() end --"));
    }

    void modifiersAreCtrlOrCtrlShift() {
        QCOMPARE(HyprlandDesktop::modifiersFor(Key::Copy), QString("CTRL"));
        QCOMPARE(HyprlandDesktop::modifiersFor(Key::Paste), QString("CTRL"));
        QCOMPARE(HyprlandDesktop::modifiersFor(Key::TerminalCopy), QString("CTRL SHIFT"));
        QCOMPARE(HyprlandDesktop::modifiersFor(Key::TerminalPaste), QString("CTRL SHIFT"));
    }

    void pressExpressionIsTheDocumentedOne() {
        QCOMPARE(HyprlandDesktop::pressExpression(sampleAddress, "CTRL", "code:54"), documentedPress);
    }

    void releaseExpressionIsTheDocumentedOne() {
        QCOMPARE(HyprlandDesktop::releaseExpression("CTRL", "code:54"), documentedRelease);
    }

    void classifyOkIsSent() {
        QCOMPARE(HyprlandDesktop::classifyDispatchReply(processOk("ok\n")).status, KeyPress::Status::Sent);
        QCOMPARE(HyprlandDesktop::classifyDispatchReply(processOk("  ok ")).status, KeyPress::Status::Sent);
    }

    void classifyOkWithAnErrorExitIsUnconfirmed() {
        // "ok" from a hyprctl that then failed says nothing either way about the key.
        const KeyPress press = HyprlandDesktop::classifyDispatchReply(processFailed(7, "ok\n"));
        QCOMPARE(press.status, KeyPress::Status::Unconfirmed);
        QVERIFY(press.detail.contains("7"));
    }

    void classifyExpectedADispatcherIsWindowChanged() {
        const KeyPress press = HyprlandDesktop::classifyDispatchReply(
            processFailed(7, "error: dispatch: expected a dispatcher, got nothing\n"));
        QCOMPARE(press.status, KeyPress::Status::WindowChanged);
    }

    void classifyKeyNotFoundIsRejectedWithTheAnswer() {
        const KeyPress press = HyprlandDesktop::classifyDispatchReply(
            processFailed(7, "error: =[C]:-1: send_key_state: key not found\n"));
        QCOMPARE(press.status, KeyPress::Status::Rejected);
        QCOMPARE(press.detail, QString("error: =[C]:-1: send_key_state: key not found"));
    }

    void classifyTimeoutIsUnconfirmed() {
        // Asked, and no answer in time: the key may be down.
        const KeyPress press = HyprlandDesktop::classifyDispatchReply(processTimedOut());
        QCOMPARE(press.status, KeyPress::Status::Unconfirmed);
        QCOMPARE(press.detail, QString("hyprctl did not answer"));
    }

    void classifyMissingProgramIsRejected() {
        const KeyPress press = HyprlandDesktop::classifyDispatchReply(processMissing());
        QCOMPARE(press.status, KeyPress::Status::Rejected);
        QCOMPARE(press.detail, QString("hyprctl could not be run"));
    }

    void classifySilentFailureIsUnconfirmedWithAPhrase() {
        const KeyPress press = HyprlandDesktop::classifyDispatchReply(processFailed(7));
        QCOMPARE(press.status, KeyPress::Status::Unconfirmed);
        QVERIFY(press.detail.contains("7"));
    }

    void classifyAbnormalExitIsUnconfirmedWhateverItWrote() {
        // A hyprctl that crashed after it was started may have delivered the
        // request: a few bytes on stderr must not make that a definite refusal.
        const KeyPress withText = HyprlandDesktop::classifyDispatchReply(
            processFailed(-1, {}, "terminate called after throwing an instance of 'std::runtime_error'\n"));
        QCOMPARE(withText.status, KeyPress::Status::Unconfirmed);
        QVERIFY(withText.detail.startsWith("hyprctl ended abnormally: terminate called"));
        QVERIFY(withText.detail.size() <= 200);

        const KeyPress silent = HyprlandDesktop::classifyDispatchReply(processFailed(-1));
        QCOMPARE(silent.status, KeyPress::Status::Unconfirmed);
        QCOMPARE(silent.detail, QString("hyprctl ended abnormally"));

        // An answer that was complete before the crash still counts.
        const KeyPress refused = HyprlandDesktop::classifyDispatchReply(
            processFailed(-1, "error: dispatch: expected a dispatcher, got nothing\n"));
        QCOMPARE(refused.status, KeyPress::Status::WindowChanged);
    }

    void pressKeyReportsAnUnconfirmedKeyWhenHyprctlTimesOut() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &) { return processTimedOut(); };
        HyprlandDesktop desktop(runner, fixedKeys(), fakeTools(), hyprlandEnvironment());
        const KeyPress press = desktop.pressKey(Key::Paste, sampleAddress);
        QCOMPARE(press.status, KeyPress::Status::Unconfirmed);
        QCOMPARE(press.detail, QString("hyprctl did not answer"));
    }

    void classifyLongAnswerIsOneBoundedLine() {
        const QByteArray answer = "error:\n" + QByteArray(500, 'x');
        const KeyPress press = HyprlandDesktop::classifyDispatchReply(processFailed(7, answer));
        QCOMPARE(press.status, KeyPress::Status::Rejected);
        QVERIFY(press.detail.size() <= 200);
        QVERIFY(!press.detail.contains('\n'));
        QVERIFY(press.detail.startsWith("error: x"));
    }

    // ---- Keys: presses ------------------------------------------------------

    void pressKeySendsOneDispatchWithTheDocumentedExpression() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &) { return processOk("ok\n"); };
        HyprlandDesktop desktop(runner, fixedKeys(), fakeTools(), hyprlandEnvironment());
        const KeyPress press = desktop.pressKey(Key::Copy, sampleAddress);
        QCOMPARE(press.status, KeyPress::Status::Sent);
        QCOMPARE(runner.calls.size(), 1);
        QCOMPARE(runner.calls[0].program, fakeHyprctl);
        QCOMPARE(runner.calls[0].arguments, (QStringList{"dispatch", documentedPress}));
        QVERIFY(runner.calls[0].input.isEmpty());
    }

    void pressKeyUsesShiftAndThePasteKeyForATerminalPaste() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &) { return processOk("ok"); };
        HyprlandDesktop desktop(runner, fixedKeys("code:54", "code:55"), fakeTools(), hyprlandEnvironment());
        QCOMPARE(desktop.pressKey(Key::TerminalPaste, sampleAddress).status, KeyPress::Status::Sent);
        QCOMPARE(desktop.pressKey(Key::TerminalCopy, sampleAddress).status, KeyPress::Status::Sent);
        QCOMPARE(desktop.pressKey(Key::Paste, sampleAddress).status, KeyPress::Status::Sent);
        QCOMPARE(runner.calls.size(), 3);
        QCOMPARE(runner.calls[0].arguments,
                 (QStringList{"dispatch", HyprlandDesktop::pressExpression(sampleAddress, "CTRL SHIFT", "code:55")}));
        QCOMPARE(runner.calls[1].arguments,
                 (QStringList{"dispatch", HyprlandDesktop::pressExpression(sampleAddress, "CTRL SHIFT", "code:54")}));
        QCOMPARE(runner.calls[2].arguments,
                 (QStringList{"dispatch", HyprlandDesktop::pressExpression(sampleAddress, "CTRL", "code:55")}));
        QVERIFY(runner.calls[0].arguments[1].contains("mods = \"CTRL SHIFT\", key = \"code:55\""));
    }

    void pressKeyReportsAChangedWindow() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &) { return processFailed(7, "error: expected a dispatcher\n"); };
        HyprlandDesktop desktop(runner, fixedKeys(), fakeTools(), hyprlandEnvironment());
        QCOMPARE(desktop.pressKey(Key::Copy, sampleAddress).status, KeyPress::Status::WindowChanged);
    }

    void pressKeyReportsARejectedKey() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &) {
            return processFailed(7, "error: =[C]:-1: send_key_state: key not found\n");
        };
        HyprlandDesktop desktop(runner, fixedKeys(), fakeTools(), hyprlandEnvironment());
        const KeyPress press = desktop.pressKey(Key::Paste, sampleAddress);
        QCOMPARE(press.status, KeyPress::Status::Rejected);
        QCOMPARE(press.detail, QString("error: =[C]:-1: send_key_state: key not found"));
    }

    void pressKeyRejectsAnInvalidAddressWithoutRunningAnything() {
        FakeProcessRunner runner;
        HyprlandDesktop desktop(runner, fixedKeys(), fakeTools(), hyprlandEnvironment());
        for (const QString &address : {QString(), QString("0x"), QString("window"), QString("0x55e4\n"),
                                       QString("0x1\" then os.execute(\"x\") end --")}) {
            const KeyPress press = desktop.pressKey(Key::Copy, address);
            QCOMPARE(press.status, KeyPress::Status::Rejected);
            QCOMPARE(press.detail, QString("invalid window address"));
        }
        QVERIFY(runner.calls.isEmpty());
    }

    void pressKeyRejectsAnInvalidKeySettingWithoutRunningAnything() {
        FakeProcessRunner runner;
        HyprlandDesktop desktop(runner, fixedKeys("code:54\" }) os.exit() --", "C"), fakeTools(),
                                hyprlandEnvironment());
        QCOMPARE(desktop.pressKey(Key::Copy, sampleAddress).status, KeyPress::Status::Rejected);
        QCOMPARE(desktop.pressKey(Key::Paste, sampleAddress).status, KeyPress::Status::Rejected);
        desktop.releaseKey(Key::Copy);
        QVERIFY(runner.calls.isEmpty());
    }

    void releaseKeySendsTheUnconditionalRelease() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &) { return processOk("ok"); };
        HyprlandDesktop desktop(runner, fixedKeys(), fakeTools(), hyprlandEnvironment());
        desktop.releaseKey(Key::Copy);
        desktop.releaseKey(Key::TerminalPaste);
        QCOMPARE(runner.calls.size(), 2);
        QCOMPARE(runner.calls[0].program, fakeHyprctl);
        QCOMPARE(runner.calls[0].arguments, (QStringList{"dispatch", documentedRelease}));
        QCOMPARE(runner.calls[1].arguments,
                 (QStringList{"dispatch", HyprlandDesktop::releaseExpression("CTRL SHIFT", "code:55")}));
    }

    void releaseKeyIsSentOnceMoreWhenItIsNotConfirmed() {
        FakeProcessRunner runner;
        int answers = 0;
        runner.handler = [&answers](const ProcessSpec &) {
            // The first release is lost, the second goes through.
            ProcessResult lost;
            lost.started = true;
            lost.timedOut = true;
            return ++answers == 1 ? lost : processOk("ok");
        };
        HyprlandDesktop desktop(runner, fixedKeys(), fakeTools(), hyprlandEnvironment());
        desktop.releaseKey(Key::Paste);
        QCOMPARE(runner.calls.size(), 2);
        QCOMPARE(runner.calls[0].arguments, runner.calls[1].arguments);
        QCOMPARE(runner.calls[1].arguments,
                 (QStringList{"dispatch", HyprlandDesktop::releaseExpression("CTRL", "code:55")}));
    }

    void releaseKeyGivesUpAfterTheSecondFailure() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &) { return processMissing(); };
        HyprlandDesktop desktop(runner, fixedKeys(), fakeTools(), hyprlandEnvironment());
        desktop.releaseKey(Key::Paste);
        QCOMPARE(runner.calls.size(), 2);
    }

    void sessionProblemOutsideHyprlandIsUnsupportedEvenWithoutTheTools() {
        // The two codes are told apart by the caller: only a missing tool in a
        // Hyprland session can still be shown as a notification.
        ToolDirectory empty({});
        QProcessEnvironment environment;
        environment.insert("XDG_CURRENT_DESKTOP", "GNOME");
        environment.insert("PATH", empty.directory());
        const std::optional<Error> problem = hyprlandSessionProblem(environment);
        QVERIFY(problem.has_value());
        QCOMPARE(problem->code, ErrorCode::Unsupported);
    }

    // ---- Key specs ----------------------------------------------------------

    void keySpecsFromTheSettingsAskForNoKeyboard() {
        FakeProcessRunner runner;
        HyprlandDesktop desktop(runner, fixedKeys("code:40", "code:41"), fakeTools(), hyprlandEnvironment());
        const HyprlandDesktop::KeySpecs specs = desktop.keySpecs();
        QCOMPARE(specs.copy, QString("code:40"));
        QCOMPARE(specs.paste, QString("code:41"));
        QCOMPARE(specs.source, QString("settings"));
        QVERIFY(runner.calls.isEmpty());
    }

    void keySpecsFromTheMainKeyboardLayout() {
        FakeProcessRunner runner;
        runner.handler = healthyAnswer;
        HyprlandDesktop desktop(runner, Config{}, fakeTools(), hyprlandEnvironment());
        const HyprlandDesktop::KeySpecs specs = desktop.keySpecs();
        // Dvorak, the main keyboard's layout, has c and v on other keys.
        QCOMPARE(specs.copy, QString("code:31"));
        QCOMPARE(specs.paste, QString("code:60"));
        QVERIFY2(specs.source.startsWith("layout "), qPrintable(specs.source));
        QCOMPARE(runner.calls.size(), 1);
        QCOMPARE(runner.calls[0].program, fakeHyprctl);
        QCOMPARE(runner.calls[0].arguments, (QStringList{"devices", "-j"}));
    }

    void keySpecsAreRemembered() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &spec) {
            return isDevicesCall(spec.program, spec.arguments) ? processOk(devicesJson) : processOk("ok");
        };
        HyprlandDesktop desktop(runner, Config{}, fakeTools(), hyprlandEnvironment());
        desktop.keySpecs();
        QCOMPARE(desktop.pressKey(Key::Copy, sampleAddress).status, KeyPress::Status::Sent);
        desktop.releaseKey(Key::Copy);
        QCOMPARE(desktop.pressKey(Key::Paste, sampleAddress).status, KeyPress::Status::Sent);
        desktop.releaseKey(Key::Paste);
        desktop.keySpecs();
        QCOMPARE(devicesCalls(runner), 1);
        QCOMPARE(runner.calls.last().arguments[1], HyprlandDesktop::releaseExpression("CTRL", "code:60"));
    }

    void keySpecsMixSettingsAndLayout() {
        FakeProcessRunner runner;
        runner.handler = healthyAnswer;
        HyprlandDesktop desktop(runner, fixedKeys("code:40", "auto"), fakeTools(), hyprlandEnvironment());
        const HyprlandDesktop::KeySpecs specs = desktop.keySpecs();
        QCOMPARE(specs.copy, QString("code:40"));
        QCOMPARE(specs.paste, QString("code:60"));
        QVERIFY2(specs.source.startsWith("settings, layout "), qPrintable(specs.source));
    }

    void keySpecsFallBackToTheDefaultsWithoutKeyboards() {
        const QList<ProcessResult> answers{processMissing(), processOk(R"({"mice": [], "keyboards": []})")};
        for (const ProcessResult &answer : answers) {
            FakeProcessRunner runner;
            runner.handler = [answer](const ProcessSpec &) { return answer; };
            HyprlandDesktop desktop(runner, Config{}, fakeTools(), hyprlandEnvironment());
            const HyprlandDesktop::KeySpecs specs = desktop.keySpecs();
            QCOMPARE(specs.copy, QString("code:54"));
            QCOMPARE(specs.paste, QString("code:55"));
            QVERIFY2(specs.source.startsWith("default: "), qPrintable(specs.source));
        }
    }

    void keySpecsFallBackToTheDefaultsForAnUnknownLayout() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &) {
            return processOk(R"({"keyboards": [{"layout": "fixer-no-such-layout", "main": true}]})");
        };
        HyprlandDesktop desktop(runner, Config{}, fakeTools(), hyprlandEnvironment());
        const HyprlandDesktop::KeySpecs specs = desktop.keySpecs();
        QCOMPARE(specs.copy, QString("code:54"));
        QCOMPARE(specs.paste, QString("code:55"));
        QCOMPARE(specs.source, QString("default: keymap unavailable"));
    }

    void parseMainKeyboardPicksTheMainEntry() {
        const Result<KeyboardLayout> layout = HyprlandDesktop::parseMainKeyboard(devicesJson);
        QVERIFY(layout.ok());
        QCOMPARE(layout.value().rules, QString("evdev"));
        QCOMPARE(layout.value().model, QString("pc105"));
        QCOMPARE(layout.value().layout, QString("us"));
        QCOMPARE(layout.value().variant, QString("dvorak"));
        QCOMPARE(layout.value().options, QString("grp:alt_shift_toggle"));
    }

    void parseMainKeyboardWithoutAMainEntryTakesTheLast() {
        const Result<KeyboardLayout> layout = HyprlandDesktop::parseMainKeyboard(
            R"({"keyboards": [{"layout": "us", "main": false}, {"layout": "us,ru", "variant": ","}]})");
        QVERIFY(layout.ok());
        QCOMPARE(layout.value().layout, QString("us,ru"));
        QCOMPARE(layout.value().variant, QString(","));
    }

    void parseMainKeyboardWithoutKeyboardsIsAnError() {
        for (const QByteArray &json : {QByteArray(R"({"keyboards": []})"), QByteArray(R"({"mice": []})"),
                                       QByteArray("not json"), QByteArray("[]")}) {
            const Result<KeyboardLayout> layout = HyprlandDesktop::parseMainKeyboard(json);
            QVERIFY2(!layout.ok(), json.constData());
            QVERIFY(layout.error().message.endsWith('.'));
        }
    }

    // ---- Clipboard: reading -------------------------------------------------

    void clipboardTextIsReadAsItIs() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &) { return processOk(privateText + "\n"); };
        HyprlandDesktop desktop(runner, Config{}, fakeTools(), hyprlandEnvironment());
        const Result<ClipboardText> text = desktop.clipboardText();
        QVERIFY(text.ok());
        QVERIFY(text.value().hasText);
        QCOMPARE(text.value().text, privateText + "\n");
        QCOMPARE(runner.calls.size(), 1);
        QCOMPARE(runner.calls[0].program, fakeWlPaste);
        QCOMPARE(runner.calls[0].arguments, (QStringList{"--no-newline", "--type", "text"}));
    }

    void clipboardTextEmptyOutputIsEmptyText() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &) { return processOk(); };
        HyprlandDesktop desktop(runner, Config{}, fakeTools(), hyprlandEnvironment());
        const Result<ClipboardText> text = desktop.clipboardText();
        QVERIFY(text.ok());
        QVERIFY(text.value().hasText);
        QVERIFY(text.value().text.isEmpty());
    }

    void clipboardTextNothingCopiedIsNoTextAndNoError() {
        for (const QByteArray &stderrText : {QByteArray("Nothing is copied\n"),
                                             QByteArray("Clipboard content is not available as requested type\n"),
                                             QByteArray("something else entirely\n")}) {
            FakeProcessRunner runner;
            runner.handler = [stderrText](const ProcessSpec &) { return processFailed(1, {}, stderrText); };
            HyprlandDesktop desktop(runner, Config{}, fakeTools(), hyprlandEnvironment());
            const Result<ClipboardText> text = desktop.clipboardText();
            QVERIFY(text.ok());
            QVERIFY(!text.value().hasText);
        }
    }

    void clipboardTextThatCannotBeReadIsAClipboardError() {
        for (const ProcessResult &failure : {processMissing(), processTimedOut()}) {
            FakeProcessRunner runner;
            runner.handler = [failure](const ProcessSpec &) { return failure; };
            HyprlandDesktop desktop(runner, Config{}, fakeTools(), hyprlandEnvironment());
            const Result<ClipboardText> text = desktop.clipboardText();
            QVERIFY(!text.ok());
            QCOMPARE(text.error().code, ErrorCode::Clipboard);
            QVERIFY(text.error().message.endsWith('.'));
        }
    }

    void primaryTextReadsThePrimarySelection() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &) { return processOk(privateText); };
        HyprlandDesktop desktop(runner, Config{}, fakeTools(), hyprlandEnvironment());
        const Result<ClipboardText> text = desktop.primaryText();
        QVERIFY(text.ok());
        QVERIFY(text.value().hasText);
        QCOMPARE(text.value().text, privateText);
        QCOMPARE(runner.calls[0].arguments, (QStringList{"--primary", "--no-newline", "--type", "text"}));
    }

    void primaryTextFailuresMatchTheClipboard() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &) { return processFailed(1, {}, "Nothing is copied\n"); };
        HyprlandDesktop desktop(runner, Config{}, fakeTools(), hyprlandEnvironment());
        QVERIFY(desktop.primaryText().ok());
        QVERIFY(!desktop.primaryText().value().hasText);

        FakeProcessRunner missing;
        missing.handler = [](const ProcessSpec &) { return processMissing(); };
        HyprlandDesktop broken(missing, Config{}, fakeTools(), hyprlandEnvironment());
        const Result<ClipboardText> text = broken.primaryText();
        QVERIFY(!text.ok());
        QCOMPARE(text.error().code, ErrorCode::Clipboard);
    }

    void readClipboardKeepsText() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &spec) {
            if (spec.arguments == QStringList{"--list-types"})
                return processOk("text/plain;charset=utf-8\ntext/plain\nUTF8_STRING\nSTRING\nTEXT\n");
            return processOk(privateText + "\n");
        };
        HyprlandDesktop desktop(runner, Config{}, fakeTools(), hyprlandEnvironment());
        const Result<ClipboardContent> content = desktop.readClipboard();
        QVERIFY(content.ok());
        QCOMPARE(content.value().kind, ClipboardContent::Kind::Text);
        QCOMPARE(content.value().data, privateText + "\n");
        QCOMPARE(runner.calls.size(), 2);
        QCOMPARE(runner.calls[0].program, fakeWlPaste);
        QCOMPARE(runner.calls[0].arguments, (QStringList{"--list-types"}));
        QCOMPARE(runner.calls[1].program, fakeWlPaste);
        QCOMPARE(runner.calls[1].arguments, (QStringList{"--no-newline", "--type", "text"}));
    }

    void readClipboardWithNothingCopiedIsEmpty() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &) { return processFailed(1, {}, "Nothing is copied\n"); };
        HyprlandDesktop desktop(runner, Config{}, fakeTools(), hyprlandEnvironment());
        const Result<ClipboardContent> content = desktop.readClipboard();
        QVERIFY(content.ok());
        QCOMPARE(content.value().kind, ClipboardContent::Kind::Empty);
        QCOMPARE(runner.calls.size(), 1);
    }

    void readClipboardWithoutTypesIsEmpty() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &) { return processOk("\n"); };
        HyprlandDesktop desktop(runner, Config{}, fakeTools(), hyprlandEnvironment());
        const Result<ClipboardContent> content = desktop.readClipboard();
        QVERIFY(content.ok());
        QCOMPARE(content.value().kind, ClipboardContent::Kind::Empty);
        QCOMPARE(runner.calls.size(), 1);
    }

    void readClipboardKeepsAnImageByteForByte() {
        const QByteArray png("\x89PNG\r\n\x1a\n\0\0\0\rIHDR\n", 18);
        FakeProcessRunner runner;
        runner.handler = [png](const ProcessSpec &spec) {
            if (spec.arguments == QStringList{"--list-types"})
                return processOk("image/jpeg\nimage/png\n");
            return processOk(png);
        };
        HyprlandDesktop desktop(runner, Config{}, fakeTools(), hyprlandEnvironment());
        const Result<ClipboardContent> content = desktop.readClipboard();
        QVERIFY(content.ok());
        QCOMPARE(content.value().kind, ClipboardContent::Kind::Other);
        QCOMPARE(content.value().mimeType, QString("image/png"));
        QCOMPARE(content.value().data, png);
        QCOMPARE(runner.calls.size(), 2);
        QCOMPARE(runner.calls[1].arguments, (QStringList{"--type", "image/png"}));
    }

    void readClipboardKeepsCopiedFilesAsAFileList() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &spec) {
            if (spec.arguments == QStringList{"--list-types"})
                return processOk("x-special/gnome-copied-files\ntext/uri-list\ntext/plain;charset=utf-8\nUTF8_STRING\n");
            return processOk("file:///home/someone/a.txt\r\n");
        };
        HyprlandDesktop desktop(runner, Config{}, fakeTools(), hyprlandEnvironment());
        const Result<ClipboardContent> content = desktop.readClipboard();
        QVERIFY(content.ok());
        QCOMPARE(content.value().kind, ClipboardContent::Kind::Other);
        QCOMPARE(content.value().mimeType, QString("text/uri-list"));
        QCOMPARE(content.value().data, QByteArray("file:///home/someone/a.txt\r\n"));
        QCOMPARE(runner.calls[1].arguments, (QStringList{"--type", "text/uri-list"}));
    }

    void readClipboardThatVanishesBetweenTheCallsIsEmpty() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &spec) {
            if (spec.arguments == QStringList{"--list-types"})
                return processOk("text/plain\n");
            return processFailed(1, {}, "Nothing is copied\n");
        };
        HyprlandDesktop desktop(runner, Config{}, fakeTools(), hyprlandEnvironment());
        const Result<ClipboardContent> content = desktop.readClipboard();
        QVERIFY(content.ok());
        QCOMPARE(content.value().kind, ClipboardContent::Kind::Empty);
    }

    void readClipboardWithoutWlPasteIsAClipboardError() {
        for (int failingCall = 1; failingCall <= 2; ++failingCall) {
            FakeProcessRunner runner;
            int call = 0;
            runner.handler = [&call, failingCall](const ProcessSpec &) {
                ++call;
                if (call == failingCall)
                    return call == 1 ? processMissing() : processTimedOut();
                return processOk("text/plain\n");
            };
            HyprlandDesktop desktop(runner, Config{}, fakeTools(), hyprlandEnvironment());
            const Result<ClipboardContent> content = desktop.readClipboard();
            QVERIFY(!content.ok());
            QCOMPARE(content.error().code, ErrorCode::Clipboard);
        }
    }

    void offersTextNeedsPlainTextAndNoFileList() {
        QVERIFY(HyprlandDesktop::offersText({"STRING"}));
        QVERIFY(HyprlandDesktop::offersText({"image/png", "UTF8_STRING"}));
        QVERIFY(HyprlandDesktop::offersText({"text/html", "text/plain"}));
        QVERIFY(!HyprlandDesktop::offersText({}));
        QVERIFY(!HyprlandDesktop::offersText({"text/html"}));
        QVERIFY(!HyprlandDesktop::offersText({"text/plain", "text/uri-list"}));
        QVERIFY(!HyprlandDesktop::offersText({"TEXT", "x-special/gnome-copied-files"}));
    }

    void preferredBinaryTypeOrder() {
        QCOMPARE(HyprlandDesktop::preferredBinaryType({}), QString());
        QCOMPARE(HyprlandDesktop::preferredBinaryType({"text/plain;charset=utf-8", "image/png"}), QString());
        QCOMPARE(HyprlandDesktop::preferredBinaryType({"image/png", "text/uri-list", "text/plain"}),
                 QString("text/uri-list"));
        QCOMPARE(HyprlandDesktop::preferredBinaryType({"image/jpeg", "image/png"}), QString("image/png"));
        QCOMPARE(HyprlandDesktop::preferredBinaryType({"application/x-a", "image/webp", "image/jpeg"}),
                 QString("image/webp"));
        QCOMPARE(HyprlandDesktop::preferredBinaryType({"application/x-a", "application/x-b"}),
                 QString("application/x-a"));
    }

    // ---- Clipboard: writing -------------------------------------------------

    void setClipboardTextSendsTextOnStdin() {
        FakeProcessRunner runner;
        HyprlandDesktop desktop(runner, Config{}, fakeTools(), hyprlandEnvironment());
        QVERIFY(desktop.setClipboardText(privateText, ClipboardMark::Plain).ok());
        QCOMPARE(runner.calls.size(), 1);
        QCOMPARE(runner.calls[0].program, fakeWlCopy);
        QCOMPARE(runner.calls[0].arguments, (QStringList{"--type", "text/plain;charset=utf-8"}));
        QCOMPARE(runner.calls[0].input, privateText);
        QVERIFY(runner.calls[0].discardOutput);
        QVERIFY(!runner.anyArgumentContains("Private"));
    }

    void setClipboardTextMarkedSensitiveAddsSensitive() {
        FakeProcessRunner runner;
        HyprlandDesktop desktop(runner, Config{}, fakeTools(), hyprlandEnvironment());
        QVERIFY(desktop.setClipboardText(privateText, ClipboardMark::Sensitive).ok());
        QCOMPARE(runner.calls[0].arguments, (QStringList{"--type", "text/plain;charset=utf-8", "--sensitive"}));
        QCOMPARE(runner.calls[0].input, privateText);
        QVERIFY(runner.calls[0].discardOutput);
        QVERIFY(!runner.anyArgumentContains("Private"));
    }

    void writeClipboardPutsOtherContentBackWithItsType() {
        const QByteArray png("\x89PNG\0data", 9);
        FakeProcessRunner runner;
        HyprlandDesktop desktop(runner, Config{}, fakeTools(), hyprlandEnvironment());
        QVERIFY(desktop.writeClipboard(contentOf(ClipboardContent::Kind::Other, png, "image/png"),
                                       ClipboardMark::Sensitive).ok());
        QVERIFY(desktop.writeClipboard(contentOf(ClipboardContent::Kind::Other, png, "image/png"),
                                       ClipboardMark::Plain).ok());
        QCOMPARE(runner.calls.size(), 2);
        QCOMPARE(runner.calls[0].program, fakeWlCopy);
        QCOMPARE(runner.calls[0].arguments, (QStringList{"--type", "image/png", "--sensitive"}));
        QCOMPARE(runner.calls[0].input, png);
        QCOMPARE(runner.calls[1].arguments, (QStringList{"--type", "image/png"}));
        QVERIFY(runner.calls[0].discardOutput && runner.calls[1].discardOutput);
    }

    void writeClipboardTextIsLikeSetClipboardText() {
        FakeProcessRunner runner;
        HyprlandDesktop desktop(runner, Config{}, fakeTools(), hyprlandEnvironment());
        QVERIFY(desktop.writeClipboard(contentOf(ClipboardContent::Kind::Text, privateText),
                                       ClipboardMark::Sensitive).ok());
        QCOMPARE(runner.calls[0].arguments, (QStringList{"--type", "text/plain;charset=utf-8", "--sensitive"}));
        QCOMPARE(runner.calls[0].input, privateText);
    }

    void writeClipboardEmptyClears() {
        FakeProcessRunner runner;
        HyprlandDesktop desktop(runner, Config{}, fakeTools(), hyprlandEnvironment());
        QVERIFY(desktop.writeClipboard(ClipboardContent{}, ClipboardMark::Sensitive).ok());
        QVERIFY(desktop.writeClipboard(contentOf(ClipboardContent::Kind::Text, {}), ClipboardMark::Plain).ok());
        QVERIFY(desktop.setClipboardText({}, ClipboardMark::Sensitive).ok());
        QCOMPARE(runner.calls.size(), 3);
        for (const FakeProcessRunner::Call &call : runner.calls) {
            QCOMPARE(call.program, fakeWlCopy);
            QCOMPARE(call.arguments, (QStringList{"--clear"}));
            QVERIFY(call.input.isEmpty());
            QVERIFY(call.discardOutput);
        }
    }

    void writeClipboardFailureIsAClipboardError() {
        for (const ProcessResult &failure : {processFailed(1), processMissing(), processTimedOut()}) {
            FakeProcessRunner runner;
            runner.handler = [failure](const ProcessSpec &) { return failure; };
            HyprlandDesktop desktop(runner, Config{}, fakeTools(), hyprlandEnvironment());
            const VoidResult written = desktop.setClipboardText(privateText, ClipboardMark::Plain);
            QVERIFY(!written.ok());
            QCOMPARE(written.error().code, ErrorCode::Clipboard);
            QCOMPARE(written.error().message, QString("The clipboard could not be written."));
            QVERIFY(!written.error().detail.contains("Private"));

            const VoidResult cleared = desktop.writeClipboard(ClipboardContent{}, ClipboardMark::Plain);
            QVERIFY(!cleared.ok());
            QCOMPARE(cleared.error().code, ErrorCode::Clipboard);
        }
    }

    void userTextTravelsOnlyOnStdin() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &spec) {
            if (nameOf(spec.program) == "wl-paste" && spec.arguments == QStringList{"--list-types"})
                return processOk("text/plain;charset=utf-8\n");
            if (nameOf(spec.program) == "wl-paste")
                return processOk(privateText);
            return processOk("ok");
        };
        HyprlandDesktop desktop(runner, fixedKeys(), fakeTools(), hyprlandEnvironment());
        const Result<ClipboardContent> saved = desktop.readClipboard();
        QVERIFY(saved.ok());
        QVERIFY(desktop.setClipboardText("fixed: " + privateText, ClipboardMark::Sensitive).ok());
        QCOMPARE(desktop.pressKey(Key::Paste, sampleAddress).status, KeyPress::Status::Sent);
        desktop.releaseKey(Key::Paste);
        QVERIFY(desktop.writeClipboard(saved.value(), ClipboardMark::Sensitive).ok());
        QVERIFY(!runner.anyArgumentContains("Private"));
        QVERIFY(!runner.anyArgumentContains("fixed:"));
        const QList<FakeProcessRunner::Call> copies = runner.callsTo(fakeWlCopy);
        QCOMPARE(copies.size(), 2);
        QCOMPARE(copies[0].input, "fixed: " + privateText);
        QCOMPARE(copies[1].input, privateText);
        for (const FakeProcessRunner::Call &call : copies)
            QVERIFY(call.discardOutput);
    }

    // ---- diagnose -----------------------------------------------------------

    void diagnoseReportsAHealthyDesktopWithoutPressingOrWriting() {
        ToolDirectory tools;
        FakeProcessRunner runner;
        runner.handler = healthyAnswer;
        HyprlandDesktop desktop(runner, Config{}, tools.tools(), hyprlandEnvironment());
        const QList<DesktopCheck> checks = desktop.diagnose();
        QCOMPARE(checks.size(), 4);
        QCOMPARE(checks[0].id, QString("session"));
        QCOMPARE(checks[1].id, QString("compositor"));
        QCOMPARE(checks[2].id, QString("clipboard"));
        QCOMPARE(checks[3].id, QString("keys"));
        for (const DesktopCheck &check : checks) {
            QVERIFY2(check.level == CheckLevel::Ok, qPrintable(check.id + ": " + check.message));
            QVERIFY(check.message.endsWith('.'));
        }
        QVERIFY(checks[1].message.contains("0.56.2"));
        QVERIFY(checks[3].message.contains("code:31"));
        QVERIFY(checks[3].message.contains("code:60"));

        QCOMPARE(runner.calls[0].arguments, (QStringList{"version", "-j"}));
        QCOMPARE(runner.calls[1].arguments, (QStringList{"dispatch", "(function() return nil end)()"}));
        QVERIFY(!runner.anyArgumentContains("send_key_state"));
        const QList<FakeProcessRunner::Call> copies = runner.callsTo(tools.path("wl-copy"));
        QCOMPARE(copies.size(), 1);
        QCOMPARE(copies[0].arguments, (QStringList{"--help"}));
        QVERIFY(runner.callsTo(tools.path("wl-paste")).isEmpty());
    }

    void diagnoseReportsTheLegacyConfiguration() {
        ToolDirectory tools;
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &spec) {
            if (nameOf(spec.program) == "hyprctl" && spec.arguments.value(0) == "dispatch")
                return processOk("Invalid dispatcher\n");
            return healthyAnswer(spec);
        };
        HyprlandDesktop desktop(runner, Config{}, tools.tools(), hyprlandEnvironment());
        const DesktopCheck compositor = checkWithId(desktop.diagnose(), "compositor");
        QCOMPARE(compositor.level, CheckLevel::Problem);
        QVERIFY2(compositor.message.contains("legacy"), qPrintable(compositor.message));
        QVERIFY(compositor.message.contains("0.56.2"));
        QVERIFY(!compositor.hint.isEmpty());
    }

    void diagnoseReportsAHyprctlThatDoesNotAnswer() {
        ToolDirectory tools;
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &spec) {
            if (nameOf(spec.program) == "hyprctl")
                return processTimedOut();
            return healthyAnswer(spec);
        };
        HyprlandDesktop desktop(runner, Config{}, tools.tools(), hyprlandEnvironment());
        const QList<DesktopCheck> checks = desktop.diagnose();
        QCOMPARE(checkWithId(checks, "compositor").level, CheckLevel::Problem);
        // Without keyboards the defaults are used: it works, but is worth knowing.
        const DesktopCheck keys = checkWithId(checks, "keys");
        QCOMPARE(keys.level, CheckLevel::Warning);
        QVERIFY(keys.message.contains("code:54"));
        QVERIFY(keys.message.contains("default"));
    }

    void diagnoseReportsAWlCopyWithoutSensitive() {
        ToolDirectory tools;
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &spec) {
            if (nameOf(spec.program) == "wl-copy")
                return processOk(oldWlCopyHelp);
            return healthyAnswer(spec);
        };
        HyprlandDesktop desktop(runner, Config{}, tools.tools(), hyprlandEnvironment());
        const DesktopCheck clipboard = checkWithId(desktop.diagnose(), "clipboard");
        QCOMPARE(clipboard.level, CheckLevel::Problem);
        QVERIFY2(clipboard.message.contains("--sensitive"), qPrintable(clipboard.message));
        QVERIFY(clipboard.hint.contains("2.2"));
    }

    void diagnoseReportsAMissingClipboardTool() {
        ToolDirectory tools({"hyprctl", "wl-copy"});
        FakeProcessRunner runner;
        runner.handler = healthyAnswer;
        HyprlandDesktop desktop(runner, Config{}, tools.tools(), hyprlandEnvironment());
        const DesktopCheck clipboard = checkWithId(desktop.diagnose(), "clipboard");
        QCOMPARE(clipboard.level, CheckLevel::Problem);
        QVERIFY2(clipboard.message.contains("wl-paste"), qPrintable(clipboard.message));
        QVERIFY(runner.callsTo(tools.path("wl-copy")).isEmpty());
    }

    void diagnoseReportsASessionThatIsNotHyprland() {
        ToolDirectory tools;
        FakeProcessRunner runner;
        runner.handler = healthyAnswer;
        QProcessEnvironment environment;
        environment.insert("XDG_CURRENT_DESKTOP", "GNOME");
        HyprlandDesktop desktop(runner, Config{}, tools.tools(), environment);
        const DesktopCheck session = checkWithId(desktop.diagnose(), "session");
        QCOMPARE(session.level, CheckLevel::Problem);
        QVERIFY(session.message.contains("GNOME"));
    }

    void diagnoseReportsAnInvalidKeySetting() {
        ToolDirectory tools;
        FakeProcessRunner runner;
        runner.handler = healthyAnswer;
        HyprlandDesktop desktop(runner, fixedKeys("C", "code:55"), tools.tools(), hyprlandEnvironment());
        const DesktopCheck keys = checkWithId(desktop.diagnose(), "keys");
        QCOMPARE(keys.level, CheckLevel::Problem);
        QVERIFY(!keys.hint.isEmpty());
    }
};

QTEST_GUILESS_MAIN(HyprlandTests)
#include "hyprland_tests.moc"
