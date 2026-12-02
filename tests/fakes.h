#pragma once

// Stand-ins shared by the tests: a clock that jumps, a desktop with one
// window, a model that answers what it is told to. Header-only and without
// Q_OBJECT, so a test file only has to include it.

#include <QByteArray>
#include <QDate>
#include <QDateTime>
#include <QList>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTime>
#include <QTimeZone>

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <utility>

#include "clock.h"
#include "desktop.h"
#include "gemini.h"
#include "history.h"
#include "lock.h"
#include "notify.h"
#include "paths.h"
#include "process.h"
#include "secrets.h"

namespace fixer::test {

// Time that moves only when someone sleeps. Events scheduled with at() or
// after() run as the clock passes them, which is how a test changes the window
// or the selection "while" the code under test is waiting.
class FakeClock final : public Clock {
public:
    qint64 elapsedMs() const override { return m_now; }
    void sleepMs(int milliseconds) override { advance(milliseconds); }
    QDateTime now() const override { return m_start.addMSecs(m_now); }

    void at(qint64 timeMs, std::function<void()> event) { m_events.emplace(timeMs, std::move(event)); }
    void after(int milliseconds, std::function<void()> event) { at(m_now + milliseconds, std::move(event)); }

    void advance(int milliseconds) {
        const qint64 target = m_now + (milliseconds > 0 ? milliseconds : 0);
        while (!m_events.empty() && m_events.begin()->first <= target) {
            auto first = m_events.begin();
            if (first->first > m_now)
                m_now = first->first;
            const std::function<void()> event = std::move(first->second);
            m_events.erase(first);
            event();
        }
        m_now = target;
    }

    // Moves the wall clock without running events: "three weeks later".
    void jumpDays(int days) { m_start = m_start.addDays(days); }

private:
    qint64 m_now = 0;
    QDateTime m_start = QDateTime(QDate(2026, 11, 30), QTime(12, 0), QTimeZone::UTC);
    std::multimap<qint64, std::function<void()>> m_events;
};

inline QString keyName(Key key) {
    switch (key) {
    case Key::Copy: return "Copy";
    case Key::TerminalCopy: return "TerminalCopy";
    case Key::Paste: return "Paste";
    case Key::TerminalPaste: return "TerminalPaste";
    }
    return "?";
}

inline ClipboardContent textContent(const QByteArray &text) {
    ClipboardContent content;
    content.kind = ClipboardContent::Kind::Text;
    content.data = text;
    return content;
}

// A desktop with one active window. The public members are the scene: set them
// before the code runs, or change them from a FakeClock event. A terminal is a
// window whose tags contain "terminal".
class FakeDesktop final : public Desktop {
public:
    explicit FakeDesktop(FakeClock &clock) : m_clock(clock) {}

    // The scene.
    WindowInfo window{"0x55e400001000", "chromium", "A private title", {}};
    std::optional<QByteArray> selection;       // what the active window has selected; none: nothing
    ClipboardContent clipboard;                // what the clipboard holds now
    ClipboardMark clipboardMark = ClipboardMark::Plain;
    std::optional<QByteArray> primary;         // the primary selection
    int copyDelayMs = 10;                      // how long the window takes to answer Copy
    int callCostMs = 0;                        // how long every call to the desktop takes

    // Failures to inject.
    std::optional<Error> unavailable;
    bool failActiveWindow = false;
    bool failClipboardReads = false;
    bool failClipboardWrites = false;
    std::optional<QString> rejectKeys;         // every press is Rejected with this detail
    bool rejectedKeyGoesDown = false;          // …although the key does go down: an answer that was wrong
    std::optional<QString> unconfirmedKeys;    // every press is Unconfirmed with this detail
    bool unconfirmedKeyGoesDown = true;        // …and whether the window gets the key all the same

    // What happened.
    struct Write {
        ClipboardContent content;
        ClipboardMark mark;
    };
    QStringList log;                           // "press Copy", "release Copy", "write sensitive", "write plain", …
    // Called with each log line as it is added: a test looks at the world at
    // that very moment ("when Paste is pressed, the result is already saved").
    std::function<void(const QString &)> onEvent;
    QList<Write> writes;                       // every clipboard write, in order
    QList<QByteArray> pasted;                  // the clipboard text at each Paste that went through
    QList<Key> held;                           // pressed and not released yet: must be empty at the end

    int presses(Key key) const { return int(log.count("press " + keyName(key))); }

    QList<DesktopCheck> checks;                // what diagnose() reports

    std::optional<Error> unavailableReason() const override { return unavailable; }
    QList<DesktopCheck> diagnose() override { return checks; }

    Result<WindowInfo> activeWindow() override {
        spend();
        if (failActiveWindow || !window.isValid())
            return Error{ErrorCode::NoActiveWindow, "There is no active window.", {}};
        return window;
    }

    bool isTerminal(const WindowInfo &info) const override { return info.tags.contains("terminal"); }

    KeyPress pressKey(Key key, const QString &windowAddress) override {
        spend();
        // Copies, because a test may change the scene from onEvent below.
        const std::optional<QString> unconfirmed = unconfirmedKeys;
        const std::optional<QString> rejected = unconfirmed ? std::nullopt : rejectKeys;
        const KeyPress answer = unconfirmed ? KeyPress{KeyPress::Status::Unconfirmed, *unconfirmed}
                                : rejected  ? KeyPress{KeyPress::Status::Rejected, *rejected}
                                            : KeyPress{KeyPress::Status::Sent, {}};
        const QString line = unconfirmed ? QString("press unconfirmed")
                             : rejected  ? QString("press rejected")
                                         : "press " + keyName(key);
        const bool goesDown = unconfirmed ? unconfirmedKeyGoesDown : (!rejected || rejectedKeyGoesDown);
        if (!goesDown) {
            note(line);
            return answer;
        }
        if (windowAddress != window.address) {
            // No key reaches a window that is no longer the active one. An
            // answer that is lost or wrong stays lost or wrong all the same.
            if (unconfirmed || rejected) {
                note(line);
                return answer;
            }
            note("press refused: window changed");
            return KeyPress{KeyPress::Status::WindowChanged, {}};
        }
        held << key;
        // The window gets the key like any other press, whatever the answer says.
        note(line);
        if (key == Key::Copy || key == Key::TerminalCopy) {
            if (selection) {
                // The window answers a little later, as a real one does.
                const QByteArray copied = *selection;
                m_clock.after(copyDelayMs, [this, copied] {
                    clipboard = textContent(copied);
                    clipboardMark = ClipboardMark::Plain;
                });
            }
        } else if (clipboard.kind == ClipboardContent::Kind::Text) {
            // The window takes the clipboard and the pasted text replaces the selection.
            pasted << clipboard.data;
            selection.reset();
        }
        return answer;
    }

    void releaseKey(Key key) override {
        spend();
        held.removeOne(key);
        note("release " + keyName(key));
    }

    Result<ClipboardContent> readClipboard() override {
        spend();
        if (failClipboardReads)
            return Error{ErrorCode::Clipboard, "The clipboard could not be read.", "injected"};
        note("read clipboard");
        return clipboard;
    }

    VoidResult writeClipboard(const ClipboardContent &content, ClipboardMark mark) override {
        spend();
        if (failClipboardWrites)
            return Error{ErrorCode::Clipboard, "The clipboard could not be written.", "injected"};
        clipboard = content;
        clipboardMark = mark;
        writes << Write{content, mark};
        note((mark == ClipboardMark::Sensitive ? "write sensitive" : "write plain"));
        return success();
    }

    VoidResult setClipboardText(const QByteArray &utf8, ClipboardMark mark) override {
        return writeClipboard(textContent(utf8), mark);
    }

    Result<ClipboardText> clipboardText() override {
        spend();
        if (failClipboardReads)
            return Error{ErrorCode::Clipboard, "The clipboard could not be read.", "injected"};
        ClipboardText text;
        if (clipboard.kind == ClipboardContent::Kind::Text) {
            text.hasText = true;
            text.text = clipboard.data;
        }
        return text;
    }

    Result<ClipboardText> primaryText() override {
        spend();
        ClipboardText text;
        if (primary) {
            text.hasText = true;
            text.text = *primary;
        }
        return text;
    }

private:
    void note(const QString &line) {
        log << line;
        if (onEvent)
            onEvent(line);
    }

    void spend() {
        if (callCostMs > 0)
            m_clock.advance(callCostMs);
    }

    FakeClock &m_clock;
};

// A model that takes `durationMs` on the fake clock and then returns `answer`.
// Events scheduled on the clock inside that time happen "during the request".
class FakeModelClient final : public ModelClient {
public:
    explicit FakeModelClient(FakeClock &clock) : m_clock(clock) {}

    GenerateResult answer{GenerateResult::Kind::Success, "fixed text", "STOP", {}};
    int durationMs = 1000;
    QStringList models{"models/gemini-3.6-flash"};
    QList<GenerateRequest> requests;           // every request made
    std::function<void()> onRequest;           // runs as a request starts

    GenerateResult generate(const GenerateRequest &request, const CancelToken *cancel) override {
        requests << request;
        if (onRequest)
            onRequest();
        m_clock.advance(durationMs);
        if (cancel && cancel->isCancelled())
            return GenerateResult{GenerateResult::Kind::Cancelled, {}, {}, {}};
        return answer;
    }

    Result<QStringList> listModels(const QString &, const CancelToken *) override { return models; }

private:
    FakeClock &m_clock;
};

class FakeSecretStore final : public SecretStore {
public:
    SecretLookup value{SecretLookup::Source::Keyring, "test-key-not-real", std::nullopt};
    int lookups = 0;

    SecretLookup lookup() override {
        ++lookups;
        return value;
    }
    VoidResult store(const QString &key) override {
        value = SecretLookup{SecretLookup::Source::Keyring, key, std::nullopt};
        return success();
    }
    VoidResult clear() override {
        value = SecretLookup{};
        return success();
    }
};

class FakeNotifier final : public Notifier {
public:
    QList<Notice> shown;                       // every notice, in order
    int flushes = 0;
    bool delivered = true;                     // what flush() answers: false simulates a helper that failed
    std::function<void(const Notice &)> onShow; // runs as a notice is shown: "what was true at that moment"

    void show(const Notice &notice) override {
        shown << notice;
        if (onShow)
            onShow(notice);
    }
    bool flush() override {
        ++flushes;
        return delivered;
    }
    bool supportsActions() const override { return true; }

    // Every line any notice showed, for "the user's text never appears" checks.
    QString allText() const {
        QString text;
        for (const Notice &notice : shown) {
            text += notice.headline + "\n" + notice.body + "\n";
            for (const NoticeAction &action : notice.actions)
                text += action.label + "\n" + action.command.join(' ') + "\n";
        }
        return text;
    }
};

// A lock that answers what the test tells it to and touches no file.
class FakeRunLock final : public RunLock {
public:
    FakeRunLock() : RunLock(Paths{}) {}

    Attempt next{State::Acquired, {}, {}};     // what tryAcquire() returns
    std::optional<RunInfo> stale;              // what takeStaleRun() returns, once
    bool held = false;
    int releases = 0;
    QString describedAction;
    QString describedHistoryId;

    Attempt tryAcquire() override {
        if (next.state == State::Acquired)
            held = true;
        return next;
    }
    std::optional<RunInfo> takeStaleRun() override {
        const std::optional<RunInfo> run = stale;
        stale.reset();
        return run;
    }
    void describe(const QString &actionName, const QString &historyId) override {
        describedAction = actionName;
        describedHistoryId = historyId;
    }
    void release() override {
        if (held)
            ++releases;
        held = false;
    }
};

inline ProcessResult processOk(const QByteArray &output = {}) {
    ProcessResult result;
    result.started = true;
    result.exitCode = 0;
    result.output = output;
    return result;
}

inline ProcessResult processFailed(int exitCode, const QByteArray &output = {}, const QByteArray &errorOutput = {}) {
    ProcessResult result;
    result.started = true;
    result.exitCode = exitCode;
    result.output = output;
    result.errorOutput = errorOutput;
    return result;
}

inline ProcessResult processMissing() { return ProcessResult{}; }

// Records every program Fixer starts and answers through `handler`. Without a
// handler every program succeeds with no output.
class FakeProcessRunner final : public ProcessRunner {
public:
    struct Call {
        QString program;
        QStringList arguments;
        QByteArray input;
        bool discardOutput = false;
        bool waitedFor = true;    // false for start() and startDetached()
    };
    QList<Call> calls;
    std::function<ProcessResult(const ProcessSpec &)> handler;

    ProcessResult run(const ProcessSpec &spec) override {
        calls << Call{spec.program, spec.arguments, spec.input, spec.discardOutput, true};
        return answer(spec);
    }
    std::unique_ptr<RunningProcess> start(const ProcessSpec &spec) override {
        calls << Call{spec.program, spec.arguments, spec.input, spec.discardOutput, false};
        return std::make_unique<Finished>(answer(spec));
    }
    bool startDetached(const QString &program, const QStringList &arguments) override {
        calls << Call{program, arguments, {}, true, false};
        return true;
    }
    int runAttached(const QString &program, const QStringList &arguments) override {
        calls << Call{program, arguments, {}, false, true};
        return attachedExitCode;
    }
    int attachedExitCode = 0;

    QList<Call> callsTo(const QString &program) const {
        QList<Call> found;
        for (const Call &call : calls)
            if (call.program == program)
                found << call;
        return found;
    }

    // True when any argument of any call contains `needle`. The user's text
    // and the API key must only ever travel on stdin.
    bool anyArgumentContains(const QString &needle) const {
        for (const Call &call : calls)
            for (const QString &argument : call.arguments)
                if (argument.contains(needle))
                    return true;
        return false;
    }

private:
    struct Finished final : RunningProcess {
        explicit Finished(ProcessResult result) : m_result(std::move(result)) {}
        ProcessResult wait(int) override { return m_result; }
        ProcessResult m_result;
    };

    ProcessResult answer(const ProcessSpec &spec) { return handler ? handler(spec) : processOk(); }
};

// A history store on a real folder that can be told to fail one save, and
// that remembers every entry as it was saved.
class ScriptedHistoryStore final : public HistoryStore {
public:
    using HistoryStore::HistoryStore;

    int failSaveNumber = 0;                    // the save that fails, counted from 1; 0: none
    int saves = 0;
    QList<HistoryEntry> saved;                 // each entry as it went to disk, in order
    std::function<void(int)> onSaved;          // runs after a save that worked, with its number

    VoidResult save(HistoryEntry &entry) override {
        ++saves;
        if (saves == failSaveNumber)
            return Error{ErrorCode::HistoryWrite, "The history entry could not be written.", "injected"};
        const VoidResult result = HistoryStore::save(entry);
        if (result.ok()) {
            saved << entry;
            if (onSaved)
                onSaved(saves);
        }
        return result;
    }
};

// The files of one test, under a temporary folder that goes away with it.
struct TempHome {
    QTemporaryDir dir;
    Paths paths;

    TempHome() {
        const QString root = dir.path();
        paths.configDir = root + "/config/fixer";
        paths.actionsDir = paths.configDir + "/actions";
        paths.configFile = paths.configDir + "/config.json";
        paths.windowConfigFile = paths.configDir + "/window.json";
        paths.catalogsDir = paths.configDir + "/i18n";
        paths.windowDir = paths.configDir + "/window";
        paths.stateDir = root + "/state/fixer";
        paths.historyDir = paths.stateDir + "/history";
        paths.disclosedFile = paths.stateDir + "/disclosed";
        paths.runtimeDir = root + "/run/fixer";
        paths.lockFile = paths.runtimeDir + "/run.lock";
        paths.runFile = paths.runtimeDir + "/run.json";
    }
};

} // namespace fixer::test
