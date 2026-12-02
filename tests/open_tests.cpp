#include <QtTest>

#include "fakes.h"
#include "open.h"

using namespace fixer;
using namespace fixer::test;

// `fixer open`: where the window program is looked for, and how an open
// window is found and focused instead of opening a second one.

namespace {

void writeProgram(const QString &path, bool executable = true) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("#!/bin/sh\nexit 0\n");
    file.close();
    QVERIFY(file.setPermissions(executable ? QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner
                                           : QFile::ReadOwner | QFile::WriteOwner));
}

QProcessEnvironment hyprland() {
    QProcessEnvironment environment;
    environment.insert("HYPRLAND_INSTANCE_SIGNATURE", "signature");
    return environment;
}

const QByteArray clients =
    "[{\"address\": \"0x55aa00000001\", \"class\": \"firefox\", \"title\": \"fixer\"},"
    " {\"address\": \"0x55aa00000002\", \"class\": \"fixer\", \"title\": \"Fixer\"},"
    " {\"address\": \"0x55aa00000003\", \"class\": \"fixer\", \"title\": \"Fixer\"}]";

} // namespace

class OpenTests : public QObject {
    Q_OBJECT

private slots:
    // ---- Finding the window program ----

    void theProgramBesideTheBinaryIsFound() {
        QTemporaryDir dir;
        writeProgram(dir.filePath("bin/fixer-window"));
        QCOMPARE(findWindowProgram(dir.filePath("bin"), QProcessEnvironment()), dir.filePath("bin/fixer-window"));
    }

    void theInstalledProgramIsFoundThroughTheRelativeFolder() {
        QTemporaryDir dir;
        QDir().mkpath(dir.filePath("bin"));
        // The folder the build recorded; a second guess covers a package's.
        bool found = false;
        for (const char *folder : {"libexec/fixer", "lib/fixer"}) {
            QTemporaryDir prefix;
            QDir().mkpath(prefix.filePath("bin"));
            writeProgram(prefix.filePath(QString(folder) + "/fixer-window"));
            const QString program = findWindowProgram(prefix.filePath("bin"), QProcessEnvironment());
            if (!program.isEmpty()) {
                QCOMPARE(program, prefix.filePath(QString(folder) + "/fixer-window"));
                found = true;
            }
        }
        QVERIFY(found);
    }

    void withoutAProgramThereIsNoWindow() {
        QTemporaryDir dir;
        QDir().mkpath(dir.filePath("bin"));
        QVERIFY(findWindowProgram(dir.filePath("bin"), QProcessEnvironment()).isEmpty());
        QVERIFY(findWindowProgram(QString(), QProcessEnvironment()).isEmpty());
    }

    void aFileThatCannotBeRunIsNotAProgram() {
        QTemporaryDir dir;
        writeProgram(dir.filePath("bin/fixer-window"), false);
        QVERIFY(findWindowProgram(dir.filePath("bin"), QProcessEnvironment()).isEmpty());
        QDir().mkpath(dir.filePath("other/fixer-window"));
        QVERIFY(findWindowProgram(dir.filePath("other"), QProcessEnvironment()).isEmpty());
    }

    void theEnvironmentNamesTheProgramAndNothingElseIsTried() {
        QTemporaryDir dir;
        writeProgram(dir.filePath("bin/fixer-window"));
        writeProgram(dir.filePath("dev/my-window"));
        QProcessEnvironment environment;
        environment.insert("FIXER_WINDOW", dir.filePath("dev/my-window"));
        QCOMPARE(findWindowProgram(dir.filePath("bin"), environment), dir.filePath("dev/my-window"));
        // A name that leads nowhere means "no window", not "look elsewhere":
        // that is how a test or a script switches the window off.
        environment.insert("FIXER_WINDOW", dir.filePath("dev/absent"));
        QVERIFY(findWindowProgram(dir.filePath("bin"), environment).isEmpty());
    }

    // ---- An open window ----

    void theFirstFixerWindowIsFoundByItsClass() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &) { return processOk(clients); };
        QCOMPARE(openWindowAddress(runner, hyprland()), QString("0x55aa00000002"));
        QCOMPARE(runner.calls.size(), 1);
        QCOMPARE(runner.calls.at(0).program, QString("hyprctl"));
        QCOMPARE(runner.calls.at(0).arguments, (QStringList{"clients", "-j"}));
    }

    void outsideHyprlandNothingIsAsked() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &) { return processOk(clients); };
        QVERIFY(openWindowAddress(runner, QProcessEnvironment()).isEmpty());
        QVERIFY(runner.calls.isEmpty());
    }

    void noFixerWindowMeansNoAddress_data() {
        QTest::addColumn<QByteArray>("answer");
        QTest::newRow("no clients") << QByteArray("[]");
        QTest::newRow("other classes") << QByteArray("[{\"address\": \"0x1\", \"class\": \"Fixer-notes\"}]");
        QTest::newRow("class in the title only") << QByteArray("[{\"address\": \"0x1\", \"class\": \"kitty\", \"title\": \"fixer\"}]");
        QTest::newRow("not json") << QByteArray("hyprctl: no socket");
        QTest::newRow("an object") << QByteArray("{\"class\": \"fixer\", \"address\": \"0x1\"}");
        QTest::newRow("a bad address") << QByteArray("[{\"address\": \"0x1\\\" }) os.exit()\", \"class\": \"fixer\"}]");
        QTest::newRow("no address") << QByteArray("[{\"class\": \"fixer\"}]");
    }

    void noFixerWindowMeansNoAddress() {
        QFETCH(QByteArray, answer);
        FakeProcessRunner runner;
        runner.handler = [answer](const ProcessSpec &) { return processOk(answer); };
        QVERIFY(openWindowAddress(runner, hyprland()).isEmpty());
    }

    void aHyprctlThatFailsMeansNoAddress() {
        FakeProcessRunner failing;
        failing.handler = [](const ProcessSpec &) { return processFailed(1, clients); };
        QVERIFY(openWindowAddress(failing, hyprland()).isEmpty());
        FakeProcessRunner missing;
        missing.handler = [](const ProcessSpec &) { return processMissing(); };
        QVERIFY(openWindowAddress(missing, hyprland()).isEmpty());
    }

    // ---- Focusing it ----

    void focusIsOneDispatchInOmarchysOwnWords() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &) { return processOk("ok\n"); };
        QVERIFY(focusWindow(runner, "0x55aa00000002"));
        QCOMPARE(runner.calls.size(), 1);
        QCOMPARE(runner.calls.at(0).arguments,
                 (QStringList{"dispatch", "hl.dsp.focus({ window = \"address:0x55aa00000002\" })"}));
        QCOMPARE(focusExpression("0x1f"), QString("hl.dsp.focus({ window = \"address:0x1f\" })"));
    }

    void focusFailsWhenHyprlandDoesNotSayOk() {
        FakeProcessRunner refused;
        refused.handler = [](const ProcessSpec &) { return processFailed(7, "error: no such window"); };
        QVERIFY(!focusWindow(refused, "0x55aa00000002"));
        FakeProcessRunner odd;
        odd.handler = [](const ProcessSpec &) { return processOk("something else"); };
        QVERIFY(!focusWindow(odd, "0x55aa00000002"));
    }

    void anAddressThatIsNotOneIsNeverDispatched() {
        FakeProcessRunner runner;
        runner.handler = [](const ProcessSpec &) { return processOk("ok"); };
        QVERIFY(!focusWindow(runner, "0x1\" }) hl.exec(\"x"));
        QVERIFY(!focusWindow(runner, QString()));
        QVERIFY(runner.calls.isEmpty());
    }
};

QTEST_GUILESS_MAIN(OpenTests)
#include "open_tests.moc"
