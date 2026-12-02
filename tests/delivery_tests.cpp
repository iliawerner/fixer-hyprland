#include <QtTest>

#include <optional>

#include "cancel.h"
#include "config.h"
#include "delivery.h"
#include "fakes.h"
#include "textutil.h"

using namespace fixer;
using namespace fixer::test;

namespace {

const QByteArray previousText("the user's own clipboard");
const QByteArray sourceWords("teh source text");
const QByteArray resultWords("the source text, fixed");

// The moment after the answer: the window still has the source text selected,
// and the clipboard holds what the user had there before the run.
struct Scene {
    FakeClock clock;
    FakeDesktop desktop{clock};
    CancelToken token;
    WindowInfo window;
    std::optional<QByteArray> sourceText = sourceWords;
    DeliveryOptions options;

    Scene() {
        desktop.selection = sourceWords;
        desktop.clipboard = textContent(previousText);
        window = desktop.window;
    }

    DeliveryResult deliver() {
        return deliverResult(desktop, clock, &token, window, sourceText, resultWords, options);
    }

    bool pressedAnything() const { return desktop.log.join('\n').contains("press"); }

    bool clipboardIs(const QByteArray &text, ClipboardMark mark) const {
        return desktop.clipboard.kind == ClipboardContent::Kind::Text && desktop.clipboard.data == text &&
               desktop.clipboardMark == mark;
    }
};

} // namespace

class DeliveryTests : public QObject {
    Q_OBJECT

private slots:
    void optionsComeFromTheConfig();
    void happyPathPastesOnceAndRestoresThePreviousClipboard();
    void clipboardIsSavedBeforeTheVerificationCopy();
    void userCopyDuringTheSettleTimeIsLeftAlone();
    void keepResultInClipboardLeavesTheResultPlain();
    void changedWindowLeavesTheResultPlainWithoutAPress();
    void missingActiveWindowCountsAsWindowChanged();
    void terminalLeavesTheResultOnTheClipboard();
    void terminalGetsTerminalPasteWhenAllowed();
    void otherSelectedTextGivesSelectionChanged();
    void noSelectionGivesSelectionGone();
    void rejectedVerificationCopyGivesKeyRejected();
    void noSourceTextPastesWithoutACopy();
    void verificationOffPastesWithoutACopy();
    void copyOnlyTouchesNoKeyAndNoWindow();
    void failingPlainWriteGivesHistoryOnly();
    void cancellationDuringVerificationRestoresTheClipboard();
    void cancellationBeforeAnythingTouchesNothing();
    void rejectedPasteLeavesTheResultPlain();
    void unconfirmedPasteIsReleasedAndSaysSo();
    void lateAnswerToTheVerificationCopyDoesNotReplaceTheResult();
    void lateCopyAfterARejectedVerificationKeyDoesNotReplaceTheResult();
    void unconfirmedVerificationKeyThatBroughtTheCopyLetsThePasteGoOn();
    void unconfirmedVerificationKeyThatBroughtNothingLeavesTheResult();
    void lateCopyAfterACancelledVerificationDoesNotReplaceTheUsersClipboard();
    void nothingToGuardWhenTheCopyArrivedOrNoKeyWentOut();
    void resultPlacedForThePasteStaysCopiedWhenItsMarkCannotBeRemoved();
    void unreadableClipboardAtTheStartLeavesTheResult();
};

void DeliveryTests::optionsComeFromTheConfig() {
    Config config;
    config.verifySelection = false;
    config.pasteInTerminals = true;
    config.keepResultInClipboard = true;
    config.pasteSettleMs = 1200;
    config.captureTimeoutMs = 900;
    const DeliveryOptions options = DeliveryOptions::fromConfig(config);
    QVERIFY(options.allowPaste);
    QVERIFY(!options.verifySelection);
    QVERIFY(options.pasteInTerminals);
    QVERIFY(options.keepResultInClipboard);
    QCOMPARE(options.pasteSettleMs, 1200);
    QCOMPARE(options.copy.timeoutMs, 900);
    QCOMPARE(options.copy.keyHoldMs, timing::keyHoldMs);
}

void DeliveryTests::happyPathPastesOnceAndRestoresThePreviousClipboard() {
    Scene scene;

    const DeliveryResult result = scene.deliver();

    QCOMPARE(result.outcome, DeliveryOutcome::PasteSent);
    QCOMPARE(result.reason, DeliveryReason::None);
    QVERIFY(result.clipboardRestored);
    QCOMPARE(scene.desktop.pasted, QList<QByteArray>{resultWords});
    QVERIFY(scene.clipboardIs(previousText, ClipboardMark::Sensitive));

    const QList<FakeDesktop::Write> &writes = scene.desktop.writes;
    QCOMPARE(writes.size(), 3);
    QVERIFY(isSentinel(writes[0].content.data));
    QCOMPARE(writes[1].content.data, resultWords);
    QCOMPARE(writes[2].content.data, previousText);
    for (const FakeDesktop::Write &write : writes)
        QCOMPARE(write.mark, ClipboardMark::Sensitive);
    QCOMPARE(scene.desktop.presses(Key::Copy), 1);
    QCOMPARE(scene.desktop.presses(Key::Paste), 1);
    QVERIFY(scene.desktop.held.isEmpty());
}

void DeliveryTests::clipboardIsSavedBeforeTheVerificationCopy() {
    Scene scene;

    QCOMPARE(scene.deliver().outcome, DeliveryOutcome::PasteSent);

    const QStringList &log = scene.desktop.log;
    QVERIFY(log.indexOf("read clipboard") >= 0);
    QVERIFY(log.indexOf("read clipboard") < log.indexOf("write sensitive"));
    // The restored content is the user's, not the source text the verification
    // copy put on the clipboard.
    QVERIFY(scene.clipboardIs(previousText, ClipboardMark::Sensitive));
    QVERIFY(scene.desktop.held.isEmpty());
}

void DeliveryTests::userCopyDuringTheSettleTimeIsLeftAlone() {
    Scene scene;
    scene.desktop.onEvent = [&scene](const QString &line) {
        if (line == "release Paste")
            scene.clock.after(100, [&scene] { scene.desktop.clipboard = textContent("copied by the user"); });
    };

    const DeliveryResult result = scene.deliver();

    QCOMPARE(result.outcome, DeliveryOutcome::PasteSent);
    QVERIFY(!result.clipboardRestored);
    QCOMPARE(scene.desktop.clipboard.data, QByteArray("copied by the user"));
    QCOMPARE(scene.desktop.writes.size(), 2);
    QVERIFY(scene.desktop.held.isEmpty());
}

void DeliveryTests::keepResultInClipboardLeavesTheResultPlain() {
    Scene scene;
    scene.options.keepResultInClipboard = true;

    const DeliveryResult result = scene.deliver();

    QCOMPARE(result.outcome, DeliveryOutcome::PasteSent);
    QVERIFY(!result.clipboardRestored);
    QCOMPARE(scene.desktop.pasted, QList<QByteArray>{resultWords});
    QVERIFY(scene.clipboardIs(resultWords, ClipboardMark::Plain));
    QCOMPARE(scene.desktop.writes.last().content.data, resultWords);
    QCOMPARE(scene.desktop.writes.last().mark, ClipboardMark::Plain);
    QVERIFY(scene.desktop.held.isEmpty());
}

void DeliveryTests::changedWindowLeavesTheResultPlainWithoutAPress() {
    Scene scene;
    scene.desktop.window.address = "0x55e400002000";

    const DeliveryResult result = scene.deliver();

    QCOMPARE(result.outcome, DeliveryOutcome::Copied);
    QCOMPARE(result.reason, DeliveryReason::WindowChanged);
    QVERIFY(scene.clipboardIs(resultWords, ClipboardMark::Plain));
    QVERIFY(!scene.pressedAnything());
    QCOMPARE(scene.desktop.writes.size(), 1);
    QVERIFY(scene.desktop.held.isEmpty());
}

void DeliveryTests::missingActiveWindowCountsAsWindowChanged() {
    Scene scene;
    scene.desktop.failActiveWindow = true;

    const DeliveryResult result = scene.deliver();

    QCOMPARE(result.outcome, DeliveryOutcome::Copied);
    QCOMPARE(result.reason, DeliveryReason::WindowChanged);
    QVERIFY(!scene.pressedAnything());
    QVERIFY(scene.desktop.held.isEmpty());
}

void DeliveryTests::terminalLeavesTheResultOnTheClipboard() {
    Scene scene;
    scene.desktop.window.tags = QStringList{"terminal"};
    scene.window = scene.desktop.window;

    const DeliveryResult result = scene.deliver();

    QCOMPARE(result.outcome, DeliveryOutcome::Copied);
    QCOMPARE(result.reason, DeliveryReason::Terminal);
    QVERIFY(scene.clipboardIs(resultWords, ClipboardMark::Plain));
    QVERIFY(!scene.pressedAnything());
    QVERIFY(scene.desktop.held.isEmpty());
}

void DeliveryTests::terminalGetsTerminalPasteWhenAllowed() {
    Scene scene;
    scene.desktop.window.tags = QStringList{"terminal"};
    scene.window = scene.desktop.window;
    scene.options.pasteInTerminals = true;

    const DeliveryResult result = scene.deliver();

    QCOMPARE(result.outcome, DeliveryOutcome::PasteSent);
    QCOMPARE(scene.desktop.presses(Key::TerminalCopy), 1);
    QCOMPARE(scene.desktop.presses(Key::TerminalPaste), 1);
    QCOMPARE(scene.desktop.presses(Key::Copy), 0);
    QCOMPARE(scene.desktop.presses(Key::Paste), 0);
    QCOMPARE(scene.desktop.pasted, QList<QByteArray>{resultWords});
    QVERIFY(scene.desktop.held.isEmpty());
}

void DeliveryTests::otherSelectedTextGivesSelectionChanged() {
    Scene scene;
    scene.desktop.selection = QByteArray("some other text");

    const DeliveryResult result = scene.deliver();

    QCOMPARE(result.outcome, DeliveryOutcome::Copied);
    QCOMPARE(result.reason, DeliveryReason::SelectionChanged);
    QVERIFY(scene.clipboardIs(resultWords, ClipboardMark::Plain));
    QCOMPARE(scene.desktop.presses(Key::Paste), 0);
    QVERIFY(scene.desktop.pasted.isEmpty());
    QVERIFY(scene.desktop.held.isEmpty());
}

void DeliveryTests::noSelectionGivesSelectionGone() {
    Scene scene;
    scene.desktop.selection.reset();

    const DeliveryResult result = scene.deliver();

    QCOMPARE(result.outcome, DeliveryOutcome::Copied);
    QCOMPARE(result.reason, DeliveryReason::SelectionGone);
    QVERIFY(scene.clipboardIs(resultWords, ClipboardMark::Plain));
    QCOMPARE(scene.desktop.presses(Key::Paste), 0);
    QVERIFY(scene.desktop.held.isEmpty());
}

void DeliveryTests::rejectedVerificationCopyGivesKeyRejected() {
    Scene scene;
    scene.desktop.rejectKeys = QString("error: send_key_state: key not found");

    const DeliveryResult result = scene.deliver();

    QCOMPARE(result.outcome, DeliveryOutcome::Copied);
    QCOMPARE(result.reason, DeliveryReason::KeyRejected);
    QVERIFY2(result.detail.contains("key not found"), qPrintable(result.detail));
    QVERIFY(scene.clipboardIs(resultWords, ClipboardMark::Plain));
    QCOMPARE(scene.desktop.log.count("release Copy"), 1);
    QVERIFY(scene.desktop.held.isEmpty());
}

void DeliveryTests::noSourceTextPastesWithoutACopy() {
    Scene scene;
    scene.sourceText.reset();

    const DeliveryResult result = scene.deliver();

    QCOMPARE(result.outcome, DeliveryOutcome::PasteSent);
    QVERIFY(result.clipboardRestored);
    QCOMPARE(scene.desktop.presses(Key::Copy), 0);
    QCOMPARE(scene.desktop.pasted, QList<QByteArray>{resultWords});
    QCOMPARE(scene.desktop.writes.size(), 2);
    QVERIFY(scene.clipboardIs(previousText, ClipboardMark::Sensitive));
    QVERIFY(scene.desktop.held.isEmpty());
}

void DeliveryTests::verificationOffPastesWithoutACopy() {
    Scene scene;
    scene.options.verifySelection = false;
    // Even another selection does not stop the paste when nobody looks.
    scene.desktop.selection = QByteArray("some other text");

    const DeliveryResult result = scene.deliver();

    QCOMPARE(result.outcome, DeliveryOutcome::PasteSent);
    QCOMPARE(scene.desktop.presses(Key::Copy), 0);
    QCOMPARE(scene.desktop.pasted, QList<QByteArray>{resultWords});
    QVERIFY(scene.clipboardIs(previousText, ClipboardMark::Sensitive));
    QVERIFY(scene.desktop.held.isEmpty());
}

void DeliveryTests::copyOnlyTouchesNoKeyAndNoWindow() {
    Scene scene;
    scene.options.allowPaste = false;
    // A window query would answer "none" and turn the reason into WindowChanged,
    // and every desktop call costs time, so the clock counts the calls made.
    scene.desktop.failActiveWindow = true;
    scene.desktop.callCostMs = 7;

    const DeliveryResult result = scene.deliver();

    QCOMPARE(result.outcome, DeliveryOutcome::Copied);
    QCOMPARE(result.reason, DeliveryReason::CopyOnly);
    QCOMPARE(scene.clock.elapsedMs(), qint64(7));
    QVERIFY(scene.clipboardIs(resultWords, ClipboardMark::Plain));
    QVERIFY(!scene.pressedAnything());
    QVERIFY(scene.desktop.held.isEmpty());
}

void DeliveryTests::failingPlainWriteGivesHistoryOnly() {
    Scene scene;
    scene.options.allowPaste = false;
    scene.desktop.failClipboardWrites = true;

    const DeliveryResult result = scene.deliver();

    QCOMPARE(result.outcome, DeliveryOutcome::HistoryOnly);
    QCOMPARE(result.reason, DeliveryReason::ClipboardError);
    QVERIFY(!result.detail.isEmpty());
    QCOMPARE(scene.desktop.clipboard.data, previousText);
    QVERIFY(scene.desktop.held.isEmpty());
}

void DeliveryTests::cancellationDuringVerificationRestoresTheClipboard() {
    Scene scene;
    scene.desktop.selection.reset();
    scene.clock.after(100, [&scene] { scene.token.cancel(); });

    const DeliveryResult result = scene.deliver();

    QCOMPARE(result.outcome, DeliveryOutcome::HistoryOnly);
    QCOMPARE(result.reason, DeliveryReason::Cancelled);
    QVERIFY(scene.clipboardIs(previousText, ClipboardMark::Sensitive));
    QCOMPARE(scene.desktop.presses(Key::Paste), 0);
    QCOMPARE(scene.desktop.log.count("release Copy"), 1);
    QVERIFY(scene.desktop.held.isEmpty());
}

void DeliveryTests::cancellationBeforeAnythingTouchesNothing() {
    Scene scene;
    scene.token.cancel();

    const DeliveryResult result = scene.deliver();

    QCOMPARE(result.outcome, DeliveryOutcome::HistoryOnly);
    QCOMPARE(result.reason, DeliveryReason::Cancelled);
    QVERIFY(scene.desktop.writes.isEmpty());
    QVERIFY(!scene.pressedAnything());
    QVERIFY(scene.desktop.held.isEmpty());
}

void DeliveryTests::rejectedPasteLeavesTheResultPlain() {
    Scene scene;
    scene.desktop.onEvent = [&scene](const QString &line) {
        if (line == "release Copy")
            scene.desktop.rejectKeys = QString("error: =[C]:-1: send_key_state: key not found");
    };

    const DeliveryResult result = scene.deliver();

    QCOMPARE(result.outcome, DeliveryOutcome::Copied);
    QCOMPARE(result.reason, DeliveryReason::KeyRejected);
    QVERIFY2(result.detail.contains("key not found"), qPrintable(result.detail));
    QVERIFY(scene.clipboardIs(resultWords, ClipboardMark::Plain));
    QVERIFY(scene.desktop.pasted.isEmpty());
    // Released all the same: a rejection does not prove the key stayed up.
    QCOMPARE(scene.desktop.log.count("release Paste"), 1);
    QVERIFY(scene.desktop.held.isEmpty());
}

void DeliveryTests::unconfirmedPasteIsReleasedAndSaysSo() {
    // hyprctl ran out of time on the Paste press. Nobody can say whether the
    // window got the key (here it did): the key goes up again, the result
    // stays on the clipboard, and the reason tells the two cases apart from a
    // key that was refused.
    for (const bool wentDown : {true, false}) {
        Scene scene;
        scene.desktop.onEvent = [&scene, wentDown](const QString &line) {
            if (line == "release Copy") {
                scene.desktop.unconfirmedKeys = QString("hyprctl did not answer");
                scene.desktop.unconfirmedKeyGoesDown = wentDown;
            }
        };

        const DeliveryResult result = scene.deliver();

        QCOMPARE(result.outcome, DeliveryOutcome::Copied);
        QCOMPARE(result.reason, DeliveryReason::PasteUnconfirmed);
        QCOMPARE(result.detail, QString("hyprctl did not answer"));
        QVERIFY(!result.clipboardRestored);
        QCOMPARE(scene.desktop.log.count("release Paste"), 1);
        QVERIFY(scene.desktop.held.isEmpty());
        QVERIFY(scene.clipboardIs(resultWords, ClipboardMark::Plain));
        QCOMPARE(scene.desktop.pasted, wentDown ? QList<QByteArray>{resultWords} : QList<QByteArray>{});
    }
}

void DeliveryTests::lateAnswerToTheVerificationCopyDoesNotReplaceTheResult() {
    // The window answers the verification copy 100 ms after its time ran out,
    // when the result is already on the clipboard for a paste by hand.
    Scene scene;
    scene.desktop.copyDelayMs = scene.options.copy.timeoutMs + 100;

    const DeliveryResult result = scene.deliver();

    QCOMPARE(result.outcome, DeliveryOutcome::Copied);
    QCOMPARE(result.reason, DeliveryReason::SelectionGone);
    QVERIFY(scene.desktop.pasted.isEmpty());
    QCOMPARE(scene.desktop.log.count("release Paste"), 0);
    QVERIFY(scene.clipboardIs(resultWords, ClipboardMark::Plain));
    // Delivery does not wait for the window: it returns when the copy's time
    // is up and says what the caller has to protect once the user is told.
    QVERIFY2(scene.clock.elapsedMs() <= scene.options.copy.timeoutMs + scene.options.copy.pollMs,
             qPrintable(QString::number(scene.clock.elapsedMs())));
    QVERIFY(result.toGuard.has_value());
    QCOMPARE(result.toGuard->kind, ClipboardContent::Kind::Text);
    QCOMPARE(result.toGuard->data, resultWords);
    QCOMPARE(result.guardMark, ClipboardMark::Plain);

    QVERIFY(guardAgainstLateCopy(scene.desktop, scene.clock, *result.toGuard, result.guardMark));
    scene.clock.advance(2000);
    QVERIFY(scene.clipboardIs(resultWords, ClipboardMark::Plain));
    // Written twice: when the copy timed out, and again over the late copy.
    int plainWrites = 0;
    for (const FakeDesktop::Write &write : scene.desktop.writes)
        if (write.content.data == resultWords && write.mark == ClipboardMark::Plain)
            ++plainWrites;
    QCOMPARE(plainWrites, 2);
    QVERIFY(scene.desktop.held.isEmpty());
}

void DeliveryTests::lateCopyAfterARejectedVerificationKeyDoesNotReplaceTheResult() {
    // The answer to the verification copy said Rejected, yet the window got
    // the key and copies a moment after the result was left for the user.
    Scene scene;
    scene.desktop.rejectKeys = QString("error: something went wrong");
    scene.desktop.rejectedKeyGoesDown = true;
    scene.desktop.copyDelayMs = 80;

    const DeliveryResult result = scene.deliver();

    QCOMPARE(result.outcome, DeliveryOutcome::Copied);
    QCOMPARE(result.reason, DeliveryReason::KeyRejected);
    // Nothing was pasted: no Paste key went up, and the window got no text.
    QVERIFY(scene.desktop.pasted.isEmpty());
    QCOMPARE(scene.desktop.log.count("release Paste"), 0);
    QVERIFY(result.toGuard.has_value());
    QCOMPARE(result.toGuard->data, resultWords);
    QCOMPARE(result.guardMark, ClipboardMark::Plain);

    QVERIFY(guardAgainstLateCopy(scene.desktop, scene.clock, *result.toGuard, result.guardMark));
    scene.clock.advance(2000);
    QVERIFY(scene.clipboardIs(resultWords, ClipboardMark::Plain));
    QVERIFY(scene.desktop.held.isEmpty());
}

void DeliveryTests::unconfirmedVerificationKeyThatBroughtTheCopyLetsThePasteGoOn() {
    // Only the verification copy's answer is lost; the copy itself arrives
    // and matches, so the paste goes on as usual.
    Scene scene;
    scene.desktop.unconfirmedKeys = QString("hyprctl did not answer");
    scene.desktop.onEvent = [&scene](const QString &line) {
        if (line == "press unconfirmed")
            scene.desktop.unconfirmedKeys.reset();
    };

    const DeliveryResult result = scene.deliver();

    QCOMPARE(result.outcome, DeliveryOutcome::PasteSent);
    QCOMPARE(result.reason, DeliveryReason::None);
    QCOMPARE(scene.desktop.pasted, QList<QByteArray>{resultWords});
    QCOMPARE(scene.desktop.log.count("release Copy"), 1);
    QCOMPARE(scene.desktop.log.count("release Paste"), 1);
    QVERIFY(scene.clipboardIs(previousText, ClipboardMark::Sensitive));
    QVERIFY(scene.desktop.held.isEmpty());
}

void DeliveryTests::unconfirmedVerificationKeyThatBroughtNothingLeavesTheResult() {
    Scene scene;
    scene.desktop.unconfirmedKeys = QString("hyprctl did not answer");
    scene.desktop.unconfirmedKeyGoesDown = false;

    const DeliveryResult result = scene.deliver();

    QCOMPARE(result.outcome, DeliveryOutcome::Copied);
    // Told apart from a refusal: Hyprland may have pressed the key.
    QCOMPARE(result.reason, DeliveryReason::KeyUnconfirmed);
    QCOMPARE(result.detail, QString("hyprctl did not answer"));
    QVERIFY(scene.desktop.pasted.isEmpty());
    QCOMPARE(scene.desktop.log.count("release Paste"), 0);
    QCOMPARE(scene.desktop.log.count("release Copy"), 1);
    // One press only, the verification copy's: no Paste was tried after it.
    QCOMPARE(scene.desktop.log.count("press unconfirmed"), 1);
    QVERIFY(scene.clipboardIs(resultWords, ClipboardMark::Plain));
    // What a late copy must not replace is the result left for the user.
    QVERIFY(result.toGuard.has_value());
    QCOMPARE(result.toGuard->kind, ClipboardContent::Kind::Text);
    QCOMPARE(result.toGuard->data, resultWords);
    QCOMPARE(result.guardMark, ClipboardMark::Plain);
    QVERIFY(scene.desktop.held.isEmpty());
}

void DeliveryTests::lateCopyAfterACancelledVerificationDoesNotReplaceTheUsersClipboard() {
    // The run is cancelled while a slow window still owes the verification
    // copy. The user's clipboard goes back, and the copy that arrives after
    // that must not take its place.
    Scene scene;
    scene.desktop.copyDelayMs = 100;
    scene.clock.after(60, [&scene] { scene.token.cancel(); });

    const DeliveryResult result = scene.deliver();

    QCOMPARE(result.outcome, DeliveryOutcome::HistoryOnly);
    QCOMPARE(result.reason, DeliveryReason::Cancelled);
    QVERIFY(scene.desktop.pasted.isEmpty());
    QCOMPARE(scene.desktop.log.count("release Paste"), 0);
    QVERIFY(scene.clipboardIs(previousText, ClipboardMark::Sensitive));
    // What has to be protected now is the user's own content.
    QVERIFY(result.toGuard.has_value());
    QCOMPARE(result.toGuard->data, previousText);
    QCOMPARE(result.guardMark, ClipboardMark::Sensitive);

    QVERIFY(guardAgainstLateCopy(scene.desktop, scene.clock, *result.toGuard, result.guardMark));
    scene.clock.advance(2000);
    QVERIFY(scene.clipboardIs(previousText, ClipboardMark::Sensitive));
    QVERIFY(scene.desktop.held.isEmpty());
}

void DeliveryTests::nothingToGuardWhenTheCopyArrivedOrNoKeyWentOut() {
    {
        Scene pasted;
        QVERIFY(!pasted.deliver().toGuard.has_value());
    }
    {
        // The copy arrived; it just was other text.
        Scene otherText;
        otherText.desktop.selection = QByteArray("something else entirely");
        const DeliveryResult result = otherText.deliver();
        QCOMPARE(result.reason, DeliveryReason::SelectionChanged);
        QVERIFY(!result.toGuard.has_value());
    }
    {
        // Another window: no key went out at all.
        Scene otherWindow;
        otherWindow.desktop.window.address = "0x55e400002000";
        const DeliveryResult result = otherWindow.deliver();
        QCOMPARE(result.reason, DeliveryReason::WindowChanged);
        QVERIFY(!result.toGuard.has_value());
    }
    {
        Scene copyOnly;
        copyOnly.options.allowPaste = false;
        QVERIFY(!copyOnly.deliver().toGuard.has_value());
    }
}

void DeliveryTests::resultPlacedForThePasteStaysCopiedWhenItsMarkCannotBeRemoved() {
    // The compositor stalls at the Paste press, and wl-copy with it. The
    // result was placed for the paste and is still on the clipboard, so the
    // outcome must not turn into "it is only in history", least of all after
    // a paste that may have gone through.
    enum class Answer { Unconfirmed, Rejected, WindowChanged };
    for (const Answer answer : {Answer::Unconfirmed, Answer::Rejected, Answer::WindowChanged}) {
        Scene scene;
        scene.desktop.onEvent = [&scene, answer](const QString &line) {
            // After the verification copy the Paste press gets its answer…
            if (line == "release Copy") {
                if (answer == Answer::Unconfirmed)
                    scene.desktop.unconfirmedKeys = QString("hyprctl did not answer");
                else if (answer == Answer::Rejected)
                    scene.desktop.rejectKeys = QString("error: something went wrong");
                else
                    scene.desktop.window.address = "0x55e400002000";
            }
            // …and from then on the clipboard cannot be written.
            if (line == "press unconfirmed" || line == "press rejected" || line == "press refused: window changed")
                scene.desktop.failClipboardWrites = true;
        };

        const DeliveryResult result = scene.deliver();

        QCOMPARE(result.outcome, DeliveryOutcome::Copied);
        const DeliveryReason expected = answer == Answer::Unconfirmed ? DeliveryReason::PasteUnconfirmed
                                        : answer == Answer::Rejected  ? DeliveryReason::KeyRejected
                                                                      : DeliveryReason::WindowChanged;
        QCOMPARE(result.reason, expected);
        QCOMPARE(result.detail.isEmpty(), answer == Answer::WindowChanged);
        // Still the result, still with the mark it was placed with.
        QVERIFY(scene.clipboardIs(resultWords, ClipboardMark::Sensitive));
        // Released after every answer except "another window is active".
        QCOMPARE(scene.desktop.log.count("release Paste"), answer == Answer::WindowChanged ? 0 : 1);
        QVERIFY(scene.desktop.held.isEmpty());
    }
}

void DeliveryTests::unreadableClipboardAtTheStartLeavesTheResult() {
    Scene scene;
    scene.desktop.failClipboardReads = true;

    const DeliveryResult result = scene.deliver();

    QCOMPARE(result.outcome, DeliveryOutcome::Copied);
    QCOMPARE(result.reason, DeliveryReason::ClipboardError);
    QVERIFY(!result.detail.isEmpty());
    QVERIFY(scene.clipboardIs(resultWords, ClipboardMark::Plain));
    QVERIFY(!scene.pressedAnything());
    QVERIFY(scene.desktop.held.isEmpty());
}

QTEST_GUILESS_MAIN(DeliveryTests)
#include "delivery_tests.moc"
