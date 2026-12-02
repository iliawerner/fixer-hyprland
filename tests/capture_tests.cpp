#include <QtTest>

#include "cancel.h"
#include "capture.h"
#include "config.h"
#include "fakes.h"
#include "textutil.h"

using namespace fixer;
using namespace fixer::test;

namespace {

// One run's world: a clock, a desktop whose window has something selected, a
// clipboard that holds the user's own text, and a token nobody has cancelled.
struct Scene {
    FakeClock clock;
    FakeDesktop desktop{clock};
    CancelToken token;
    WindowInfo window;
    CaptureOptions options;

    Scene() {
        desktop.selection = QByteArray("selected words");
        desktop.clipboard = textContent("the user's own clipboard");
        window = desktop.window;
    }

    CaptureResult capture() { return captureSelection(desktop, clock, &token, window, options); }

    // The clock reading at the moment a line is logged, -1 when it never is.
    qint64 timeOf(const QString &line) const {
        const auto found = m_times.find(line);
        return found == m_times.end() ? -1 : found->second;
    }

    void recordTimes() {
        desktop.onEvent = [this](const QString &line) {
            if (m_times.find(line) == m_times.end())
                m_times[line] = clock.elapsedMs();
        };
    }

private:
    std::map<QString, qint64> m_times;
};

bool isPrevious(const FakeDesktop &desktop) {
    return desktop.clipboard.kind == ClipboardContent::Kind::Text &&
           desktop.clipboard.data == "the user's own clipboard" && desktop.clipboardMark == ClipboardMark::Sensitive;
}

} // namespace

class CaptureTests : public QObject {
    Q_OBJECT

private slots:
    void optionsComeFromTheConfig();
    void selectionIsReturnedExactlyAndPreviousClipboardComesBack();
    void everyClipboardWriteIsSensitive();
    void fastWindowIsReleasedAtOnce();
    void slowWindowIsReleasedAtKeyHoldAndStillCaptured();
    void noSelectionGivesNoSelectionAfterTheTimeout();
    void anotherWindowAtThePressGivesWindowChangedWithoutAPress();
    void windowChangingDuringTheWaitGivesWindowChanged();
    void rejectedKeyGivesKeyRejectedWithTheDetail();
    void lateCopyAfterARejectedKeyIsPutRight();
    void unconfirmedPressThatBroughtACopyIsACapture();
    void unconfirmedPressThatBroughtNothingIsAKeyProblem();
    void lateCopyIsExpectedExactlyWhenTheWindowMayStillAnswer();
    void terminalWindowGetsTerminalCopy();
    void cancellationDuringTheWaitReleasesTheKey();
    void strictPassesWhenPrimaryIsEqual();
    void strictFailsWhenPrimaryDiffers();
    void strictFailsWhenPrimaryIsAbsent();
    void textOneCharacterOverTheLimitIsTooLong();
    void previousNonTextClipboardComesBackIdentical();
    void leftoverSentinelComesBackAsEmpty();
    void unreadableClipboardGivesClipboardErrorWithoutAPress();
    void unwritableClipboardGivesClipboardError();
    void confirmedCopyLeavesTheCopyOnTheClipboard();
    void captureSaysWhatItPutBack();
    void lateCopyAfterTheTimeoutIsPutRight();
    void guardLeavesAQuietClipboardAlone();
    void guardPutsBackAnEmptyClipboard();
    void guardIgnoresWhatIsNotALateCopy();
};

void CaptureTests::optionsComeFromTheConfig() {
    Config config;
    config.captureTimeoutMs = 750;
    config.maxInputChars = 1234;
    config.strictSelection = true;
    const CaptureOptions options = CaptureOptions::fromConfig(config);
    QCOMPARE(options.copy.timeoutMs, 750);
    QCOMPARE(options.copy.keyHoldMs, timing::keyHoldMs);
    QCOMPARE(options.copy.pollMs, timing::clipboardPollMs);
    QCOMPARE(options.copy.writeTimeoutMs, timing::clipboardWriteMs);
    QCOMPARE(options.maxInputChars, 1234);
    QVERIFY(options.strict);
}

void CaptureTests::selectionIsReturnedExactlyAndPreviousClipboardComesBack() {
    Scene scene;
    const QByteArray selected("Привет, мир 👋\nвторая строка");
    scene.desktop.selection = selected;

    const CaptureResult result = scene.capture();

    QCOMPARE(result.status, CaptureResult::Status::Captured);
    QCOMPARE(result.text, selected);
    QVERIFY(isPrevious(scene.desktop));
    QCOMPARE(scene.desktop.writes.last().content.data, QByteArray("the user's own clipboard"));
    QCOMPARE(scene.desktop.writes.last().mark, ClipboardMark::Sensitive);
    QVERIFY(scene.desktop.held.isEmpty());
}

void CaptureTests::everyClipboardWriteIsSensitive() {
    Scene scene;
    QCOMPARE(scene.capture().status, CaptureResult::Status::Captured);

    QCOMPARE(scene.desktop.writes.size(), 2);
    QVERIFY(isSentinel(scene.desktop.writes.first().content.data));
    for (const FakeDesktop::Write &write : scene.desktop.writes)
        QCOMPARE(write.mark, ClipboardMark::Sensitive);
    QVERIFY(scene.desktop.held.isEmpty());
}

void CaptureTests::fastWindowIsReleasedAtOnce() {
    Scene scene;
    scene.desktop.copyDelayMs = 10;
    scene.recordTimes();

    const CaptureResult result = scene.capture();

    QCOMPARE(result.status, CaptureResult::Status::Captured);
    const qint64 held = scene.timeOf("release Copy") - scene.timeOf("press Copy");
    QVERIFY2(held < scene.options.copy.keyHoldMs, qPrintable(QString::number(held)));
    QVERIFY2(result.elapsedMs <= 10 + scene.options.copy.pollMs, qPrintable(QString::number(result.elapsedMs)));
    QCOMPARE(scene.desktop.log.count("release Copy"), 1);
    QVERIFY(scene.desktop.held.isEmpty());
}

void CaptureTests::slowWindowIsReleasedAtKeyHoldAndStillCaptured() {
    Scene scene;
    scene.desktop.copyDelayMs = 80;
    scene.recordTimes();

    const CaptureResult result = scene.capture();

    QCOMPARE(result.status, CaptureResult::Status::Captured);
    QCOMPARE(result.text, QByteArray("selected words"));
    QCOMPARE(scene.timeOf("release Copy") - scene.timeOf("press Copy"), qint64(scene.options.copy.keyHoldMs));
    QVERIFY(result.elapsedMs >= 80);
    QVERIFY(result.elapsedMs <= 80 + scene.options.copy.pollMs);
    QCOMPARE(scene.desktop.log.count("release Copy"), 1);
    QVERIFY(scene.desktop.held.isEmpty());
}

void CaptureTests::noSelectionGivesNoSelectionAfterTheTimeout() {
    Scene scene;
    scene.desktop.selection.reset();

    const CaptureResult result = scene.capture();

    QCOMPARE(result.status, CaptureResult::Status::NoSelection);
    QCOMPARE(result.elapsedMs, scene.options.copy.timeoutMs);
    QVERIFY(result.text.isEmpty());
    QVERIFY(isPrevious(scene.desktop));
    QCOMPARE(scene.desktop.log.count("release Copy"), 1);
    QVERIFY(scene.desktop.held.isEmpty());
}

void CaptureTests::anotherWindowAtThePressGivesWindowChangedWithoutAPress() {
    Scene scene;
    scene.desktop.window.address = "0x55e400002000";

    const CaptureResult result = scene.capture();

    QCOMPARE(result.status, CaptureResult::Status::WindowChanged);
    QCOMPARE(scene.desktop.presses(Key::Copy), 0);
    QVERIFY(!scene.desktop.log.join('\n').contains("release"));
    QVERIFY(isPrevious(scene.desktop));
    QVERIFY(scene.desktop.held.isEmpty());
}

void CaptureTests::windowChangingDuringTheWaitGivesWindowChanged() {
    Scene scene;
    scene.desktop.copyDelayMs = 80;
    scene.clock.after(30, [&scene] { scene.desktop.window.address = "0x55e400002000"; });

    const CaptureResult result = scene.capture();

    QCOMPARE(result.status, CaptureResult::Status::WindowChanged);
    QVERIFY(result.text.isEmpty());
    QVERIFY(isPrevious(scene.desktop));
    QVERIFY(scene.desktop.held.isEmpty());
}

void CaptureTests::rejectedKeyGivesKeyRejectedWithTheDetail() {
    Scene scene;
    scene.desktop.rejectKeys = QString("error: =[C]:-1: send_key_state: key not found");

    const CaptureResult result = scene.capture();

    QCOMPARE(result.status, CaptureResult::Status::KeyRejected);
    QVERIFY2(result.detail.contains("key not found"), qPrintable(result.detail));
    // Released all the same, and the caller is told to watch for a copy.
    QCOMPARE(scene.desktop.log.count("release Copy"), 1);
    QVERIFY(result.lateCopyPossible);
    QVERIFY(isPrevious(scene.desktop));
    QVERIFY(scene.desktop.held.isEmpty());
}

void CaptureTests::lateCopyAfterARejectedKeyIsPutRight() {
    // The answer said Rejected, yet the window got the key and copies a moment
    // after the user's clipboard is back.
    Scene scene;
    scene.desktop.rejectKeys = QString("error: something went wrong");
    scene.desktop.rejectedKeyGoesDown = true;
    scene.desktop.copyDelayMs = 80;

    const CaptureResult result = scene.capture();
    QCOMPARE(result.status, CaptureResult::Status::KeyRejected);
    QCOMPARE(scene.desktop.log.count("release Copy"), 1);
    QVERIFY(scene.desktop.held.isEmpty());
    QVERIFY(result.lateCopyPossible);

    QVERIFY(guardAgainstLateCopy(scene.desktop, scene.clock, result.restored, ClipboardMark::Sensitive));
    scene.clock.advance(2000);
    QVERIFY(isPrevious(scene.desktop));
}

void CaptureTests::unconfirmedPressThatBroughtACopyIsACapture() {
    // hyprctl ran out of time, but the compositor did press the key: the copy
    // arrives, so the run goes on as if the press had been confirmed.
    Scene scene;
    scene.desktop.unconfirmedKeys = QString("hyprctl did not answer");

    const CaptureResult result = scene.capture();

    QCOMPARE(result.status, CaptureResult::Status::Captured);
    QCOMPARE(result.text, QByteArray("selected words"));
    QVERIFY(!result.lateCopyPossible);
    QCOMPARE(scene.desktop.log.count("release Copy"), 1);
    QVERIFY(scene.desktop.held.isEmpty());
    QVERIFY(isPrevious(scene.desktop));
}

void CaptureTests::unconfirmedPressThatBroughtNothingIsAKeyProblem() {
    // Nobody knows whether the key was pressed, so "nothing is selected"
    // would be a guess. It is reported as the key problem it is.
    Scene scene;
    scene.desktop.unconfirmedKeys = QString("hyprctl did not answer");
    scene.desktop.unconfirmedKeyGoesDown = false;

    const CaptureResult result = scene.capture();

    QCOMPARE(result.status, CaptureResult::Status::KeyUnconfirmed);
    QCOMPARE(result.detail, QString("hyprctl did not answer"));
    QVERIFY(result.elapsedMs >= scene.options.copy.timeoutMs);
    QVERIFY(result.lateCopyPossible);
    // Released although it may never have gone down: that is the safe side.
    QCOMPARE(scene.desktop.log.count("release Copy"), 1);
    QVERIFY(scene.desktop.held.isEmpty());
    QVERIFY(isPrevious(scene.desktop));
}

void CaptureTests::lateCopyIsExpectedExactlyWhenTheWindowMayStillAnswer() {
    {
        Scene captured;
        QVERIFY(!captured.capture().lateCopyPossible);
    }
    {
        Scene nothing;
        nothing.desktop.selection.reset();
        const CaptureResult result = nothing.capture();
        QCOMPARE(result.status, CaptureResult::Status::NoSelection);
        QVERIFY(result.lateCopyPossible);
    }
    {
        Scene cancelled;
        cancelled.desktop.copyDelayMs = 200;
        cancelled.clock.after(100, [&cancelled] { cancelled.token.cancel(); });
        const CaptureResult result = cancelled.capture();
        QCOMPARE(result.status, CaptureResult::Status::Cancelled);
        QVERIFY(result.lateCopyPossible);
    }
    {
        // Cancelled before the press: no key went out, so no copy can come.
        Scene early;
        early.token.cancel();
        const CaptureResult result = early.capture();
        QCOMPARE(result.status, CaptureResult::Status::Cancelled);
        QVERIFY(!result.lateCopyPossible);
        QVERIFY(!early.desktop.log.join('\n').contains("press"));
    }
    {
        // Another window: the compositor proved that nothing was pressed.
        Scene otherWindow;
        otherWindow.window.address = "0x55e400002000";
        const CaptureResult result = otherWindow.capture();
        QCOMPARE(result.status, CaptureResult::Status::WindowChanged);
        QVERIFY(!result.lateCopyPossible);
    }
    {
        // The copy arrived, even if it is then turned down for its length.
        Scene tooLong;
        tooLong.options.maxInputChars = 3;
        const CaptureResult result = tooLong.capture();
        QCOMPARE(result.status, CaptureResult::Status::TooLong);
        QVERIFY(!result.lateCopyPossible);
    }
}

void CaptureTests::terminalWindowGetsTerminalCopy() {
    Scene scene;
    scene.desktop.window.tags = QStringList{"terminal"};
    scene.window = scene.desktop.window;

    const CaptureResult result = scene.capture();

    QCOMPARE(result.status, CaptureResult::Status::Captured);
    QCOMPARE(scene.desktop.presses(Key::TerminalCopy), 1);
    QCOMPARE(scene.desktop.presses(Key::Copy), 0);
    QCOMPARE(scene.desktop.log.count("release TerminalCopy"), 1);
    QVERIFY(scene.desktop.held.isEmpty());
}

void CaptureTests::cancellationDuringTheWaitReleasesTheKey() {
    Scene scene;
    scene.desktop.selection.reset();
    scene.clock.after(100, [&scene] { scene.token.cancel(); });

    const CaptureResult result = scene.capture();

    QCOMPARE(result.status, CaptureResult::Status::Cancelled);
    QVERIFY(result.elapsedMs < scene.options.copy.timeoutMs);
    QCOMPARE(scene.desktop.log.count("release Copy"), 1);
    QVERIFY(isPrevious(scene.desktop));
    QVERIFY(scene.desktop.held.isEmpty());
}

void CaptureTests::strictPassesWhenPrimaryIsEqual() {
    Scene scene;
    scene.options.strict = true;
    scene.desktop.primary = QByteArray("selected words");

    const CaptureResult result = scene.capture();

    QCOMPARE(result.status, CaptureResult::Status::Captured);
    QCOMPARE(result.text, QByteArray("selected words"));
    QVERIFY(scene.desktop.held.isEmpty());
}

void CaptureTests::strictFailsWhenPrimaryDiffers() {
    Scene scene;
    scene.options.strict = true;
    scene.desktop.primary = QByteArray("something selected elsewhere");

    const CaptureResult result = scene.capture();

    QCOMPARE(result.status, CaptureResult::Status::StrictMismatch);
    QVERIFY(isPrevious(scene.desktop));
    QVERIFY(scene.desktop.held.isEmpty());
}

void CaptureTests::strictFailsWhenPrimaryIsAbsent() {
    Scene scene;
    scene.options.strict = true;
    scene.desktop.primary.reset();

    const CaptureResult result = scene.capture();

    QCOMPARE(result.status, CaptureResult::Status::StrictMismatch);
    QVERIFY(isPrevious(scene.desktop));
    QVERIFY(scene.desktop.held.isEmpty());
}

void CaptureTests::textOneCharacterOverTheLimitIsTooLong() {
    Scene atLimit;
    atLimit.options.maxInputChars = 5;
    atLimit.desktop.selection = QByteArray("abcd👋"); // five code points, eight bytes
    QCOMPARE(atLimit.capture().status, CaptureResult::Status::Captured);
    QVERIFY(atLimit.desktop.held.isEmpty());

    Scene overLimit;
    overLimit.options.maxInputChars = 5;
    overLimit.desktop.selection = QByteArray("Привет"); // six code points, twelve bytes
    const CaptureResult result = overLimit.capture();
    QCOMPARE(result.status, CaptureResult::Status::TooLong);
    QCOMPARE(result.detail, QString("6"));
    QVERIFY(isPrevious(overLimit.desktop));
    QVERIFY(overLimit.desktop.held.isEmpty());
}

void CaptureTests::previousNonTextClipboardComesBackIdentical() {
    Scene scene;
    ClipboardContent image;
    image.kind = ClipboardContent::Kind::Other;
    image.mimeType = "image/png";
    image.data = QByteArray("\x89PNG\r\n\x1a\n\0\0binary", 16);
    scene.desktop.clipboard = image;

    QCOMPARE(scene.capture().status, CaptureResult::Status::Captured);

    QCOMPARE(scene.desktop.clipboard.kind, ClipboardContent::Kind::Other);
    QCOMPARE(scene.desktop.clipboard.mimeType, QString("image/png"));
    QCOMPARE(scene.desktop.clipboard.data, image.data);
    QCOMPARE(scene.desktop.clipboardMark, ClipboardMark::Sensitive);
    QVERIFY(scene.desktop.held.isEmpty());
}

void CaptureTests::leftoverSentinelComesBackAsEmpty() {
    Scene scene;
    scene.desktop.clipboard = textContent(makeSentinel());

    QCOMPARE(scene.capture().status, CaptureResult::Status::Captured);

    QCOMPARE(scene.desktop.clipboard.kind, ClipboardContent::Kind::Empty);
    QVERIFY(scene.desktop.clipboard.data.isEmpty());
    QCOMPARE(scene.desktop.writes.last().mark, ClipboardMark::Sensitive);
    QVERIFY(scene.desktop.held.isEmpty());
}

void CaptureTests::unreadableClipboardGivesClipboardErrorWithoutAPress() {
    Scene scene;
    scene.desktop.failClipboardReads = true;

    const CaptureResult result = scene.capture();

    QCOMPARE(result.status, CaptureResult::Status::ClipboardError);
    QVERIFY(!result.detail.isEmpty());
    QVERIFY(!scene.desktop.log.join('\n').contains("press"));
    QVERIFY(scene.desktop.writes.isEmpty());
    QVERIFY(scene.desktop.held.isEmpty());
}

void CaptureTests::unwritableClipboardGivesClipboardError() {
    Scene scene;
    scene.desktop.failClipboardWrites = true;

    const CaptureResult result = scene.capture();

    QCOMPARE(result.status, CaptureResult::Status::ClipboardError);
    QVERIFY(!result.detail.isEmpty());
    QVERIFY(!scene.desktop.log.join('\n').contains("press"));
    QCOMPARE(scene.desktop.clipboard.data, QByteArray("the user's own clipboard"));
    QVERIFY(scene.desktop.held.isEmpty());
}

void CaptureTests::confirmedCopyLeavesTheCopyOnTheClipboard() {
    Scene scene;

    const ConfirmedCopy copy =
        confirmedCopy(scene.desktop, scene.clock, &scene.token, scene.window, scene.options.copy);

    QCOMPARE(copy.status, ConfirmedCopy::Status::Copied);
    QCOMPARE(copy.text, QByteArray("selected words"));
    QCOMPARE(scene.desktop.clipboard.data, QByteArray("selected words"));
    QCOMPARE(scene.desktop.writes.size(), 1);
    QVERIFY(scene.desktop.held.isEmpty());
}

void CaptureTests::captureSaysWhatItPutBack() {
    Scene scene;
    const CaptureResult result = scene.capture();
    QCOMPARE(result.restored.kind, ClipboardContent::Kind::Text);
    QCOMPARE(result.restored.data, QByteArray("the user's own clipboard"));

    // A sentinel left by a killed run goes back as an empty clipboard.
    Scene leftover;
    leftover.desktop.clipboard = textContent(makeSentinel());
    QCOMPARE(leftover.capture().restored.kind, ClipboardContent::Kind::Empty);
}

void CaptureTests::lateCopyAfterTheTimeoutIsPutRight() {
    // The window answers Copy 100 ms after its time ran out, when the user's
    // clipboard is already back. The guard puts it back once more.
    Scene scene;
    scene.desktop.copyDelayMs = scene.options.copy.timeoutMs + 100;

    const CaptureResult result = scene.capture();
    QCOMPARE(result.status, CaptureResult::Status::NoSelection);
    QVERIFY(isPrevious(scene.desktop));

    const qint64 before = scene.clock.elapsedMs();
    const qsizetype writesBefore = scene.desktop.writes.size();
    QVERIFY(guardAgainstLateCopy(scene.desktop, scene.clock, result.restored, ClipboardMark::Sensitive));

    QVERIFY(isPrevious(scene.desktop));
    QCOMPARE(scene.desktop.writes.size(), writesBefore + 1);
    // It ends as soon as the clipboard is right again.
    const qint64 guarded = scene.clock.elapsedMs() - before;
    QVERIFY2(guarded <= 100 + scene.options.copy.pollMs, qPrintable(QString::number(guarded)));
    QVERIFY(scene.desktop.held.isEmpty());
}

void CaptureTests::guardLeavesAQuietClipboardAlone() {
    Scene scene;
    scene.desktop.selection.reset();
    const CaptureResult result = scene.capture();
    QCOMPARE(result.status, CaptureResult::Status::NoSelection);

    const qint64 before = scene.clock.elapsedMs();
    const qsizetype writesBefore = scene.desktop.writes.size();
    QVERIFY(!guardAgainstLateCopy(scene.desktop, scene.clock, result.restored, ClipboardMark::Sensitive));

    QCOMPARE(scene.desktop.writes.size(), writesBefore);
    QCOMPARE(scene.clock.elapsedMs() - before, qint64(timing::lateCopyGraceMs));
    QVERIFY(isPrevious(scene.desktop));
}

void CaptureTests::guardPutsBackAnEmptyClipboard() {
    // Nothing was on the clipboard before the run, so nothing is after it.
    Scene scene;
    scene.desktop.clipboard = ClipboardContent{};
    scene.desktop.copyDelayMs = scene.options.copy.timeoutMs + 40;

    const CaptureResult result = scene.capture();
    QCOMPARE(result.status, CaptureResult::Status::NoSelection);
    QCOMPARE(result.restored.kind, ClipboardContent::Kind::Empty);

    QVERIFY(guardAgainstLateCopy(scene.desktop, scene.clock, result.restored, ClipboardMark::Sensitive));
    QCOMPARE(scene.desktop.clipboard.kind, ClipboardContent::Kind::Empty);
}

void CaptureTests::guardIgnoresWhatIsNotALateCopy() {
    FakeClock clock;
    FakeDesktop desktop(clock);
    const ClipboardContent expected = textContent("what the user had");

    // The expected text itself, a sentinel, empty text and a clipboard without
    // text are all left alone.
    const QList<ClipboardContent> harmless{expected, textContent(makeSentinel()), textContent(""), ClipboardContent{}};
    for (const ClipboardContent &shown : harmless) {
        desktop.clipboard = shown;
        QVERIFY(!guardAgainstLateCopy(desktop, clock, expected, ClipboardMark::Sensitive, 45, 15));
    }
    QVERIFY(desktop.writes.isEmpty());

    // A restored file list reads back as text, and it is still what was expected.
    ClipboardContent files;
    files.kind = ClipboardContent::Kind::Other;
    files.mimeType = "text/uri-list";
    files.data = "file:///home/user/notes.txt\r\n";
    desktop.clipboard = textContent(files.data);
    QVERIFY(!guardAgainstLateCopy(desktop, clock, files, ClipboardMark::Sensitive, 45, 15));
    QVERIFY(desktop.writes.isEmpty());

    // A clipboard that cannot be read is not an answer either way.
    desktop.failClipboardReads = true;
    QVERIFY(!guardAgainstLateCopy(desktop, clock, expected, ClipboardMark::Sensitive, 45, 15));
    QVERIFY(desktop.writes.isEmpty());
}

QTEST_GUILESS_MAIN(CaptureTests)
#include "capture_tests.moc"
