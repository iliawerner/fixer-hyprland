#include "capture.h"

#include <algorithm>
#include <optional>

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

// Keeps track of the one key a confirmed copy holds down. The destructor
// releases it as well, so no path out of confirmedCopy() can leave a key down,
// and release() is idempotent, so the key goes up exactly once.
class HeldKey {
public:
    HeldKey(Desktop &desktop, Key key) : m_desktop(desktop), m_key(key) {}
    ~HeldKey() { release(); }
    HeldKey(const HeldKey &) = delete;
    HeldKey &operator=(const HeldKey &) = delete;

    bool isDown() const { return m_down; }
    void release() {
        if (!m_down)
            return;
        m_down = false;
        m_desktop.releaseKey(m_key);
    }

private:
    Desktop &m_desktop;
    Key m_key;
    bool m_down = true;
};

// Writes the sentinel and reads the clipboard until it shows it. A write
// becomes visible only after wl-copy has taken the selection, and pressing
// Copy before that would let the old content pass for the window's answer.
std::optional<QString> placeSentinel(Desktop &desktop, Clock &clock, const QByteArray &sentinel, int pollMs,
                                     int writeTimeoutMs) {
    const VoidResult written = desktop.setClipboardText(sentinel, ClipboardMark::Sensitive);
    if (!written.ok())
        return describe(written.error());
    const qint64 start = clock.elapsedMs();
    while (true) {
        const Result<ClipboardText> current = desktop.clipboardText();
        if (!current.ok())
            return describe(current.error());
        if (current.value().hasText && current.value().text == sentinel)
            return std::nullopt;
        const qint64 waited = clock.elapsedMs() - start;
        if (waited >= writeTimeoutMs)
            return QString("The clipboard did not show the marker within %1 ms.").arg(writeTimeoutMs);
        clock.sleepMs(int(std::min<qint64>(std::max(pollMs, 1), writeTimeoutMs - waited)));
    }
}

ConfirmedCopy copyFailure(ConfirmedCopy::Status status, const QString &detail = {}, int elapsedMs = 0) {
    ConfirmedCopy copy;
    copy.status = status;
    copy.detail = detail;
    copy.elapsedMs = elapsedMs;
    return copy;
}

// A wait that ended without a copy although the key went out, or may have:
// the window can still answer, and the caller is told so.
ConfirmedCopy unanswered(ConfirmedCopy::Status status, const QString &detail, int elapsedMs) {
    ConfirmedCopy copy = copyFailure(status, detail, elapsedMs);
    copy.lateCopyPossible = true;
    return copy;
}

// How long to sleep before the next look at the clipboard: one poll interval,
// but never past the moment the key is due to go up or the wait runs out, so
// both happen on time and not up to one interval late.
int nextSleepMs(qint64 elapsed, bool keyDown, const CopyOptions &options) {
    qint64 sleep = std::max(options.pollMs, 1);
    if (keyDown && elapsed < options.keyHoldMs)
        sleep = std::min(sleep, options.keyHoldMs - elapsed);
    sleep = std::min(sleep, options.timeoutMs - elapsed);
    return int(std::max<qint64>(sleep, 1));
}

// Steps 3 and 4 of the confirmed copy, after a press that went out.
ConfirmedCopy awaitCopy(Desktop &desktop, Clock &clock, const CancelToken *cancel, HeldKey &key,
                        const QByteArray &sentinel, const CopyOptions &options) {
    const qint64 pressedAt = clock.elapsedMs();
    while (true) {
        const Result<ClipboardText> current = desktop.clipboardText();
        const int elapsed = int(clock.elapsedMs() - pressedAt);
        if (!current.ok()) {
            key.release();
            return unanswered(ConfirmedCopy::Status::ClipboardError, describe(current.error()), elapsed);
        }
        const ClipboardText &text = current.value();
        if (text.hasText && !text.text.isEmpty() && text.text != sentinel) {
            // The copy is here: there is no reason to hold the key any longer.
            key.release();
            ConfirmedCopy copy;
            copy.status = ConfirmedCopy::Status::Copied;
            copy.text = text.text;
            copy.elapsedMs = elapsed;
            return copy;
        }
        if (isCancelled(cancel)) {
            key.release();
            return unanswered(ConfirmedCopy::Status::Cancelled, {}, elapsed);
        }
        if (key.isDown() && elapsed >= options.keyHoldMs)
            key.release();
        if (elapsed >= options.timeoutMs) {
            key.release();
            return unanswered(ConfirmedCopy::Status::Nothing, {}, elapsed);
        }
        clock.sleepMs(nextSleepMs(elapsed, key.isDown(), options));
    }
}

// What capture puts back: the saved content, except a sentinel left by a
// killed run, which would otherwise survive as the user's "previous" clipboard.
ClipboardContent contentToRestore(const ClipboardContent &saved) {
    if (saved.kind == ClipboardContent::Kind::Text && isSentinel(saved.data))
        return ClipboardContent{};
    return saved;
}

CaptureResult captureFailure(CaptureResult::Status status, const QString &detail = {}, int elapsedMs = 0) {
    CaptureResult result;
    result.status = status;
    result.detail = detail;
    result.elapsedMs = elapsedMs;
    return result;
}

CaptureResult statusOfCopyFailure(const ConfirmedCopy &copy) {
    switch (copy.status) {
    case ConfirmedCopy::Status::Copied:
        break;
    case ConfirmedCopy::Status::Nothing:
        return captureFailure(CaptureResult::Status::NoSelection, {}, copy.elapsedMs);
    case ConfirmedCopy::Status::WindowChanged:
        return captureFailure(CaptureResult::Status::WindowChanged, {}, copy.elapsedMs);
    case ConfirmedCopy::Status::KeyRejected:
        return captureFailure(CaptureResult::Status::KeyRejected, copy.detail, copy.elapsedMs);
    case ConfirmedCopy::Status::KeyUnconfirmed:
        return captureFailure(CaptureResult::Status::KeyUnconfirmed, copy.detail, copy.elapsedMs);
    case ConfirmedCopy::Status::ClipboardError:
        return captureFailure(CaptureResult::Status::ClipboardError, copy.detail, copy.elapsedMs);
    case ConfirmedCopy::Status::Cancelled:
        return captureFailure(CaptureResult::Status::Cancelled, {}, copy.elapsedMs);
    }
    return captureFailure(CaptureResult::Status::ClipboardError, "Unexpected copy status.", copy.elapsedMs);
}

CaptureResult fromCopyFailure(const ConfirmedCopy &copy) {
    CaptureResult result = statusOfCopyFailure(copy);
    result.lateCopyPossible = copy.lateCopyPossible;
    return result;
}

// strict_selection: the window's copy must also be what PRIMARY holds, which
// rules out a copy of something other than the visible selection.
bool matchesPrimary(Desktop &desktop, const QByteArray &copied) {
    const Result<ClipboardText> primary = desktop.primaryText();
    return primary.ok() && primary.value().hasText && primary.value().text == copied;
}

// The checks on a copy that arrived, in the order the header gives.
CaptureResult judgeCopy(Desktop &desktop, const WindowInfo &window, const ConfirmedCopy &copy,
                        const CaptureOptions &options) {
    const Result<WindowInfo> active = desktop.activeWindow();
    if (!active.ok() || active.value().address != window.address)
        return captureFailure(CaptureResult::Status::WindowChanged, {}, copy.elapsedMs);
    if (options.strict && !matchesPrimary(desktop, copy.text))
        return captureFailure(CaptureResult::Status::StrictMismatch, {}, copy.elapsedMs);
    const int characters = codePointCount(QString::fromUtf8(copy.text));
    if (characters > options.maxInputChars)
        return captureFailure(CaptureResult::Status::TooLong, QString::number(characters), copy.elapsedMs);
    CaptureResult result;
    result.status = CaptureResult::Status::Captured;
    result.text = copy.text;
    result.elapsedMs = copy.elapsedMs;
    return result;
}

} // namespace

CopyOptions CopyOptions::fromConfig(const Config &config) {
    CopyOptions options;
    options.timeoutMs = config.captureTimeoutMs;
    options.keyHoldMs = timing::keyHoldMs;
    options.pollMs = timing::clipboardPollMs;
    options.writeTimeoutMs = timing::clipboardWriteMs;
    return options;
}

CaptureOptions CaptureOptions::fromConfig(const Config &config) {
    CaptureOptions options;
    options.copy = CopyOptions::fromConfig(config);
    options.maxInputChars = config.maxInputChars;
    options.strict = config.strictSelection;
    return options;
}

ConfirmedCopy confirmedCopy(Desktop &desktop, Clock &clock, const CancelToken *cancel, const WindowInfo &window,
                            const CopyOptions &options) {
    const QByteArray sentinel = makeSentinel();
    if (const std::optional<QString> problem =
            placeSentinel(desktop, clock, sentinel, options.pollMs, options.writeTimeoutMs))
        return copyFailure(ConfirmedCopy::Status::ClipboardError, *problem);
    // A run cancelled while the sentinel settled presses nothing at all.
    if (isCancelled(cancel))
        return copyFailure(ConfirmedCopy::Status::Cancelled);

    const Key key = desktop.isTerminal(window) ? Key::TerminalCopy : Key::Copy;
    const KeyPress press = desktop.pressKey(key, window.address);
    switch (press.status) {
    case KeyPress::Status::Sent:
    case KeyPress::Status::Unconfirmed:
        break;
    case KeyPress::Status::WindowChanged:
        return copyFailure(ConfirmedCopy::Status::WindowChanged);
    case KeyPress::Status::Rejected:
        // Released all the same, and the caller is told to watch for a copy:
        // a key left down repeats in the user's window, and neither costs
        // anything should the answer ever be wrong.
        desktop.releaseKey(key);
        return unanswered(ConfirmedCopy::Status::KeyRejected, singleLine(press.detail, 300), 0);
    }

    HeldKey held(desktop, key);
    ConfirmedCopy copy = awaitCopy(desktop, clock, cancel, held, sentinel, options);
    // A press nobody confirmed that brought a copy was a press, and the run
    // goes on. One that brought nothing may never have happened: "nothing is
    // selected" would be a guess, so what is reported is what is known.
    if (press.status == KeyPress::Status::Unconfirmed && copy.status == ConfirmedCopy::Status::Nothing) {
        copy.status = ConfirmedCopy::Status::KeyUnconfirmed;
        copy.detail = singleLine(press.detail, 300);
    }
    return copy;
}

CaptureResult captureSelection(Desktop &desktop, Clock &clock, const CancelToken *cancel, const WindowInfo &window,
                               const CaptureOptions &options) {
    const Result<ClipboardContent> saved = desktop.readClipboard();
    if (!saved.ok())
        return captureFailure(CaptureResult::Status::ClipboardError, describe(saved.error()));

    const ConfirmedCopy copy = confirmedCopy(desktop, clock, cancel, window, options.copy);
    CaptureResult result = copy.status == ConfirmedCopy::Status::Copied ? judgeCopy(desktop, window, copy, options)
                                                                         : fromCopyFailure(copy);

    // Put back what the user had, on every path: the sentinel or the copied
    // text must not stay on the clipboard while the request runs. A failed
    // restore does not change the outcome of the capture itself.
    result.restored = contentToRestore(saved.value());
    const VoidResult restored = desktop.writeClipboard(result.restored, ClipboardMark::Sensitive);
    if (debugEnabled())
        debugStep(QString("capture: status %1, %2 ms, %3 bytes, restored %4")
                      .arg(int(result.status))
                      .arg(result.elapsedMs)
                      .arg(result.text.size())
                      .arg(restored.ok() ? 1 : 0));
    return result;
}

bool guardAgainstLateCopy(Desktop &desktop, Clock &clock, const ClipboardContent &expected, ClipboardMark mark,
                          int graceMs, int pollMs) {
    const qint64 start = clock.elapsedMs();
    while (true) {
        // A clipboard that cannot be read just now is looked at again; the
        // guard has nothing to report and nobody to report it to.
        const Result<ClipboardText> current = desktop.clipboardText();
        if (current.ok()) {
            const ClipboardText &text = current.value();
            // Compared by bytes whatever the kind: a restored file list reads
            // back as text too, and it is still what was expected.
            const bool isOurs = expected.kind != ClipboardContent::Kind::Empty && text.text == expected.data;
            if (text.hasText && !text.text.isEmpty() && !isSentinel(text.text) && !isOurs) {
                const VoidResult rewritten = desktop.writeClipboard(expected, mark);
                if (debugEnabled())
                    debugStep(QString("late copy: %1 bytes arrived after the timeout, put back %2")
                                  .arg(text.text.size())
                                  .arg(rewritten.ok() ? 1 : 0));
                return true;
            }
        }
        const qint64 waited = clock.elapsedMs() - start;
        if (waited >= graceMs)
            return false;
        clock.sleepMs(int(std::min<qint64>(std::max(pollMs, 1), graceMs - waited)));
    }
}

} // namespace fixer
