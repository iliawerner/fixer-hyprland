// The notifiers: the exact argument lists of both helpers, replacing the
// previous notification by the id it printed, and never waiting in show().

#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

#include <memory>
#include <utility>

#include "fakes.h"
#include "notify.h"

using namespace fixer;
using namespace fixer::test;

namespace {

// Counts how often a started helper is waited for, which FakeProcessRunner
// cannot see: settling is a wait on the pending helper.
class WaitCountingRunner final : public ProcessRunner {
public:
    explicit WaitCountingRunner(FakeProcessRunner &inner) : m_inner(inner) {}

    int waits = 0;

    ProcessResult run(const ProcessSpec &spec) override { return m_inner.run(spec); }
    std::unique_ptr<RunningProcess> start(const ProcessSpec &spec) override {
        return std::make_unique<Counted>(m_inner.start(spec), waits);
    }
    bool startDetached(const QString &program, const QStringList &arguments) override {
        return m_inner.startDetached(program, arguments);
    }
    int runAttached(const QString &program, const QStringList &arguments) override {
        return m_inner.runAttached(program, arguments);
    }

private:
    struct Counted final : RunningProcess {
        Counted(std::unique_ptr<RunningProcess> inner, int &waits) : m_inner(std::move(inner)), m_waits(waits) {}
        ProcessResult wait(int timeoutMs) override {
            ++m_waits;
            return m_inner->wait(timeoutMs);
        }
        std::unique_ptr<RunningProcess> m_inner;
        int &m_waits;
    };

    FakeProcessRunner &m_inner;
};

Notice fullNotice() {
    Notice notice;
    notice.headline = "Fix grammar";
    notice.body = "Working…";
    notice.urgency = Notice::Urgency::Low;
    notice.timeoutMs = 40000;
    notice.transient = true;
    notice.actions << NoticeAction{"Cancel", {"fixer", "cancel"}};
    return notice;
}

// Every helper prints the next id, as notification services do.
void answerWithIds(FakeProcessRunner &runner, QList<QByteArray> outputs) {
    auto queue = std::make_shared<QList<QByteArray>>(std::move(outputs));
    runner.handler = [queue](const ProcessSpec &) {
        return processOk(queue->isEmpty() ? QByteArray() : queue->takeFirst());
    };
}

bool hasReplace(const QStringList &arguments) { return arguments.contains("-r"); }

QString replaceId(const QStringList &arguments) {
    const qsizetype at = arguments.indexOf("-r");
    return at >= 0 && at + 1 < arguments.size() ? arguments[at + 1] : QString();
}

void makeExecutable(const QString &path) {
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("#!/bin/sh\nexit 0\n");
    file.close();
    QVERIFY(file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
}

} // namespace

class NotifyTests : public QObject {
    Q_OBJECT

private slots:
    void omarchyArgumentsForAFullNotice() {
        Notice notice = fullNotice();
        notice.actions << NoticeAction{"Retry", {"fixer", "retry", "3f6c2c1e"}};
        QCOMPARE(OmarchyNotifier::arguments(notice, 0),
                 (QStringList{"--app-name", "Fixer", "-u", "low", "-t", "40000", "-p", "--transient", "Fix grammar",
                              "Working…", "--action", "Cancel", "fixer", "cancel", "--action", "Retry", "fixer",
                              "retry", "3f6c2c1e"}));
    }

    void omarchyArgumentsNeverLetAHeadlineOrBodyBeAnOption() {
        // The helper has no "--": a headline that is an option word would be
        // read as one. The leading dash becomes the hyphen U+2010.
        const QString hyphen = QString(QChar(0x2010));
        Notice notice = fullNotice();
        notice.headline = "-p";
        notice.body = "--exec";
        QStringList arguments = OmarchyNotifier::arguments(notice, 0);
        QVERIFY(arguments.contains(hyphen + "p"));
        QVERIFY(arguments.contains(hyphen + "-exec"));
        QVERIFY(!arguments.contains("--exec"));
        // The only "-p" left is the helper's own option, before the headline.
        QCOMPARE(arguments.count("-p"), 1);
        QVERIFY(arguments.indexOf("-p") < arguments.indexOf(hyphen + "p"));

        notice.headline = "--urgency=critical";
        notice.body = "-50% off";
        arguments = OmarchyNotifier::arguments(notice, 0);
        QVERIFY(arguments.contains(hyphen + "-urgency=critical"));
        QVERIFY(arguments.contains(hyphen + "50% off"));
        for (const QString &argument : arguments)
            QVERIFY2(!argument.startsWith("--urgency"), qPrintable(argument));

        // A dash anywhere else is left alone.
        notice.headline = "Fix - grammar";
        notice.body = "Done — paste with Super+V";
        arguments = OmarchyNotifier::arguments(notice, 0);
        QVERIFY(arguments.contains("Fix - grammar"));
        QVERIFY(arguments.contains("Done — paste with Super+V"));
    }

    void omarchyArgumentsWithoutABody() {
        Notice notice;
        notice.headline = "Fixer";
        notice.urgency = Notice::Urgency::Normal;
        notice.timeoutMs = 15000;
        notice.transient = false;
        QCOMPARE(OmarchyNotifier::arguments(notice, 0),
                 (QStringList{"--app-name", "Fixer", "-u", "normal", "-t", "15000", "-p", "Fixer"}));
    }

    void omarchyArgumentsWithoutATimeout() {
        Notice notice = fullNotice();
        notice.timeoutMs = -1;
        notice.urgency = Notice::Urgency::Critical;
        notice.actions.clear();
        QCOMPARE(OmarchyNotifier::arguments(notice, 0),
                 (QStringList{"--app-name", "Fixer", "-u", "critical", "-p", "--transient", "Fix grammar",
                              "Working…"}));
    }

    void omarchyArgumentsKeepATimeoutOfZero() {
        Notice notice = fullNotice();
        notice.timeoutMs = 0;
        QVERIFY(OmarchyNotifier::arguments(notice, 0).join(' ').contains("-t 0 "));
    }

    void omarchyArgumentsWithAReplaceId() {
        Notice notice = fullNotice();
        notice.actions.clear();
        QCOMPARE(OmarchyNotifier::arguments(notice, 42),
                 (QStringList{"--app-name", "Fixer", "-u", "low", "-t", "40000", "-r", "42", "-p", "--transient",
                              "Fix grammar", "Working…"}));
    }

    void omarchyArgumentsKeepOnlyThreeActions() {
        Notice notice = fullNotice();
        notice.actions = {NoticeAction{"One", {"fixer", "one"}}, NoticeAction{"Two", {"fixer", "two"}},
                          NoticeAction{"Three", {"fixer", "three"}}, NoticeAction{"Four", {"fixer", "four"}}};
        const QStringList arguments = OmarchyNotifier::arguments(notice, 0);
        QCOMPARE(arguments.count("--action"), 3);
        QVERIFY(arguments.contains("Three"));
        QVERIFY(!arguments.contains("Four"));
        QVERIFY(!arguments.contains("four"));
        QCOMPARE(arguments.mid(arguments.size() - 3), (QStringList{"Three", "fixer", "three"}));
    }

    void desktopArgumentsForAFullNotice() {
        QCOMPARE(DesktopNotifier::arguments(fullNotice(), 0),
                 (QStringList{"-a", "Fixer", "-u", "low", "-t", "40000", "-p", "-e", "--", "Fix grammar",
                              "Working…"}));
    }

    void desktopArgumentsWithoutABody() {
        Notice notice;
        notice.headline = "Fixer";
        notice.urgency = Notice::Urgency::Normal;
        notice.timeoutMs = 15000;
        notice.transient = false;
        QCOMPARE(DesktopNotifier::arguments(notice, 0),
                 (QStringList{"-a", "Fixer", "-u", "normal", "-t", "15000", "-p", "--", "Fixer"}));
    }

    void desktopArgumentsWithoutATimeout() {
        Notice notice = fullNotice();
        notice.timeoutMs = -1;
        QCOMPARE(DesktopNotifier::arguments(notice, 0),
                 (QStringList{"-a", "Fixer", "-u", "low", "-p", "-e", "--", "Fix grammar", "Working…"}));
    }

    void desktopArgumentsWithAReplaceId() {
        QCOMPARE(DesktopNotifier::arguments(fullNotice(), 7),
                 (QStringList{"-a", "Fixer", "-u", "low", "-t", "40000", "-r", "7", "-p", "-e", "--",
                              "Fix grammar", "Working…"}));
    }

    void desktopArgumentsDropAllActions() {
        Notice notice = fullNotice();
        notice.actions = {NoticeAction{"One", {"fixer", "one"}}, NoticeAction{"Two", {"fixer", "two"}},
                          NoticeAction{"Three", {"fixer", "three"}}, NoticeAction{"Four", {"fixer", "four"}}};
        const QStringList arguments = DesktopNotifier::arguments(notice, 0);
        QVERIFY(!arguments.contains("--action"));
        QVERIFY(!arguments.contains("One"));
        QVERIFY(!arguments.contains("fixer"));
    }

    void showStartsTheHelperWithoutWaiting() {
        FakeProcessRunner fake;
        WaitCountingRunner runner(fake);
        OmarchyNotifier notifier(runner);

        notifier.show(fullNotice());
        QCOMPARE(fake.calls.size(), 1);
        QCOMPARE(fake.calls[0].program, QString("omarchy-notification-send"));
        QVERIFY(!fake.calls[0].waitedFor);
        QCOMPARE(fake.calls[0].arguments, OmarchyNotifier::arguments(fullNotice(), 0));
        QCOMPARE(runner.waits, 0);
    }

    void secondShowReplacesWithThePrintedId() {
        FakeProcessRunner fake;
        answerWithIds(fake, {"17\n", "17\n", "17\n"});
        OmarchyNotifier notifier(fake);

        notifier.show(fullNotice());
        notifier.show(fullNotice());
        notifier.show(fullNotice());
        QCOMPARE(fake.calls.size(), 3);
        QVERIFY(!hasReplace(fake.calls[0].arguments));
        QCOMPARE(replaceId(fake.calls[1].arguments), QString("17"));
        QCOMPARE(replaceId(fake.calls[2].arguments), QString("17"));
    }

    void desktopSecondShowReplacesWithThePrintedId() {
        FakeProcessRunner fake;
        answerWithIds(fake, {"  23  \n"});
        DesktopNotifier notifier(fake, "/usr/bin/notify-send");

        notifier.show(fullNotice());
        notifier.show(fullNotice());
        QCOMPARE(fake.calls.size(), 2);
        QCOMPARE(fake.calls[0].program, QString("/usr/bin/notify-send"));
        QVERIFY(!fake.calls[0].waitedFor);
        QVERIFY(!hasReplace(fake.calls[0].arguments));
        QCOMPARE(replaceId(fake.calls[1].arguments), QString("23"));
    }

    void garbageOutputLeavesNoReplace() {
        FakeProcessRunner fake;
        answerWithIds(fake, {"not an id\n", "-5\n"});
        OmarchyNotifier notifier(fake);

        notifier.show(fullNotice());
        notifier.show(fullNotice());
        notifier.show(fullNotice());
        QVERIFY(!hasReplace(fake.calls[1].arguments));
        QVERIFY(!hasReplace(fake.calls[2].arguments));
    }

    void failedHelperIsIgnored() {
        FakeProcessRunner fake;
        fake.handler = [](const ProcessSpec &) { return processFailed(1, "9\n", "no notification service"); };
        DesktopNotifier notifier(fake);

        notifier.show(fullNotice());
        notifier.show(fullNotice());
        notifier.flush();
        QCOMPARE(fake.calls.size(), 2);
        QVERIFY(!hasReplace(fake.calls[1].arguments));
    }

    void missingHelperIsIgnored() {
        FakeProcessRunner fake;
        fake.handler = [](const ProcessSpec &) { return processMissing(); };
        OmarchyNotifier notifier(fake);

        notifier.show(fullNotice());
        notifier.show(fullNotice());
        notifier.flush();
        QCOMPARE(fake.calls.size(), 2);
    }

    void showSettlesThePreviousHelperFirst() {
        FakeProcessRunner fake;
        WaitCountingRunner runner(fake);
        OmarchyNotifier notifier(runner);

        notifier.show(fullNotice());
        QCOMPARE(runner.waits, 0);
        notifier.show(fullNotice());
        QCOMPARE(runner.waits, 1);
    }

    void flushSettlesThePendingHelperOnce() {
        FakeProcessRunner fake;
        answerWithIds(fake, {"5\n"});
        WaitCountingRunner runner(fake);
        OmarchyNotifier notifier(runner);

        notifier.show(fullNotice());
        notifier.flush();
        QCOMPARE(runner.waits, 1);
        notifier.flush();
        QCOMPARE(runner.waits, 1);
        // The id read by flush() is the one the next notice replaces.
        notifier.show(fullNotice());
        QCOMPARE(replaceId(fake.calls[1].arguments), QString("5"));
    }

    void flushWithNothingPendingDoesNothing() {
        FakeProcessRunner fake;
        WaitCountingRunner runner(fake);
        DesktopNotifier notifier(runner);

        notifier.flush();
        QCOMPARE(runner.waits, 0);
        QVERIFY(fake.calls.isEmpty());
    }

    void flushSaysWhetherTheLastNoticeWasHandedOver() {
        FakeProcessRunner fake;
        OmarchyNotifier notifier(fake);
        // Nothing shown yet, so nothing failed.
        QVERIFY(notifier.flush());

        fake.handler = [](const ProcessSpec &) { return processOk("7\n"); };
        notifier.show(fullNotice());
        QVERIFY(notifier.flush());
        QVERIFY(notifier.flush()); // asked again, the answer stays

        fake.handler = [](const ProcessSpec &) { return processFailed(1, {}, "no notification service"); };
        notifier.show(fullNotice());
        QVERIFY(!notifier.flush());
        QVERIFY(!notifier.flush());

        fake.handler = [](const ProcessSpec &) { return processMissing(); };
        notifier.show(fullNotice());
        QVERIFY(!notifier.flush());

        // A later notice that goes through makes it true again.
        fake.handler = [](const ProcessSpec &) { return processOk("8\n"); };
        notifier.show(fullNotice());
        QVERIFY(notifier.flush());
    }

    void desktopNotifierFlushSaysWhetherTheLastNoticeWasHandedOver() {
        FakeProcessRunner fake;
        DesktopNotifier notifier(fake);
        QVERIFY(notifier.flush());

        fake.handler = [](const ProcessSpec &) {
            ProcessResult hung;
            hung.started = true;
            hung.timedOut = true;
            return hung;
        };
        notifier.show(fullNotice());
        QVERIFY(!notifier.flush());

        fake.handler = [](const ProcessSpec &) { return processOk("3\n"); };
        notifier.show(fullNotice());
        QVERIFY(notifier.flush());
    }

    void destructorSettlesThePendingHelper() {
        FakeProcessRunner fake;
        WaitCountingRunner runner(fake);
        {
            OmarchyNotifier omarchy(runner);
            omarchy.show(fullNotice());
            DesktopNotifier desktop(runner);
            desktop.show(fullNotice());
            QCOMPARE(runner.waits, 0);
        }
        QCOMPARE(runner.waits, 2);
    }

    void supportsActionsOnlyOnOmarchy() {
        FakeProcessRunner fake;
        QVERIFY(OmarchyNotifier(fake).supportsActions());
        QVERIFY(!DesktopNotifier(fake).supportsActions());
        QVERIFY(!NullNotifier().supportsActions());
    }

    void nullNotifierDoesNothing() {
        NullNotifier notifier;
        // Nothing was given to it yet, so nothing was lost.
        QVERIFY(notifier.flush());
        notifier.show(fullNotice());
        // It shows nothing and says so: the notice reached nobody.
        QVERIFY(!notifier.flush());
        QVERIFY(!notifier.supportsActions());
    }

    void makeNotifierPrefersOmarchyThenNotifySendThenNothing() {
        QTemporaryDir bin;
        QVERIFY(bin.isValid());
        const QByteArray savedPath = qgetenv("PATH");
        qputenv("PATH", bin.path().toUtf8());
        FakeProcessRunner fake;

        const std::unique_ptr<Notifier> none = makeNotifier(fake);
        makeExecutable(bin.path() + "/notify-send");
        const std::unique_ptr<Notifier> desktop = makeNotifier(fake);
        makeExecutable(bin.path() + "/omarchy-notification-send");
        const std::unique_ptr<Notifier> omarchy = makeNotifier(fake);
        qputenv("PATH", savedPath);

        QVERIFY(dynamic_cast<NullNotifier *>(none.get()));
        QVERIFY(dynamic_cast<DesktopNotifier *>(desktop.get()));
        QVERIFY(dynamic_cast<OmarchyNotifier *>(omarchy.get()));
        QVERIFY(fake.calls.isEmpty());
    }
};

QTEST_GUILESS_MAIN(NotifyTests)
#include "notify_tests.moc"
