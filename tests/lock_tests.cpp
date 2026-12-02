#include <QCoreApplication>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QStandardPaths>
#include <QSysInfo>
#include <QTemporaryDir>
#include <QtTest>

#include <cstdio>

#include <sys/stat.h>
#include <unistd.h>

#include "fakes.h"
#include "lock.h"

using namespace fixer;
using namespace fixer::test;

namespace {

// Contention inside one process proves little about two processes, so the
// Busy cases run this same program a second time as the holder of the lock.
const char *const holderVariable = "FIXER_TEST_LOCK_HOLDER";
const QString heldAction = "Held action";
const QString heldId = "held-id";

constexpr int holderTimeoutMs = 10000;

Paths pathsForRuntime(const QString &runtimeDir) {
    Paths paths;
    paths.runtimeDir = runtimeDir;
    paths.lockFile = runtimeDir + "/run.lock";
    paths.runFile = runtimeDir + "/run.json";
    return paths;
}

// The holder: takes the lock in `runtimeDir`, describes itself, says "ready"
// and waits until it is killed, without ever releasing the lock.
int runHolder(int argc, char **argv, const QString &runtimeDir) {
    // QLockFile records the application name and checks it against the
    // holder's executable, so the holder needs an application object.
    QCoreApplication app(argc, argv);
    RunLock lock(pathsForRuntime(runtimeDir));
    const RunLock::Attempt attempt = lock.tryAcquire();
    if (attempt.state != RunLock::State::Acquired) {
        std::fprintf(stderr, "holder could not take the lock: %s\n", qPrintable(attempt.error));
        return 1;
    }
    lock.describe(heldAction, heldId);
    std::fputs("ready\n", stdout);
    std::fflush(stdout);
    for (;;)
        ::pause();
}

int modeOf(const QString &path) {
    struct stat info {};
    if (::stat(QFile::encodeName(path).constData(), &info) != 0)
        return -1;
    return int(info.st_mode & 07777);
}

// A lock file as QLockFile writes it.
bool writeLockFile(const QString &path, qint64 pid, const QByteArray &program, const QByteArray &machineId,
                   const QByteArray &bootId) {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    const QByteArray content = QByteArray::number(pid) + '\n' + program + '\n' +
                               QSysInfo::machineHostName().toUtf8() + '\n' + machineId + '\n' + bootId + '\n';
    return file.write(content) == content.size();
}

// A live process whose program is called "fixer" and that is no run of
// Fixer: a copy of sleep under that name.
class Namesake {
public:
    ~Namesake() {
        if (m_process.state() != QProcess::NotRunning) {
            m_process.kill();
            m_process.waitForFinished(holderTimeoutMs);
        }
    }

    bool start() {
        const QString sleep = QStandardPaths::findExecutable("sleep");
        const QString copy = m_folder.path() + "/fixer";
        if (sleep.isEmpty() || !QFile::copy(sleep, copy))
            return false;
        QFile::setPermissions(copy, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        m_process.start(copy, {"30"});
        return m_process.waitForStarted(holderTimeoutMs);
    }

    qint64 pid() const { return m_process.processId(); }
    bool goneWithin(int milliseconds) { return m_process.waitForFinished(milliseconds); }

private:
    QTemporaryDir m_folder;
    QProcess m_process;
};

QByteArray fileBytes(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return file.readAll();
}

QJsonObject readJsonFile(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return QJsonDocument::fromJson(file.readAll()).object();
}

// A second process that holds the lock. Whatever a test does, the process
// does not outlive it.
class Holder {
public:
    ~Holder() {
        if (m_process.state() != QProcess::NotRunning) {
            m_process.kill();
            m_process.waitForFinished(holderTimeoutMs);
        }
    }

    // Starts the holder and waits until it has the lock. Empty on success,
    // otherwise what went wrong.
    QString start(const QString &runtimeDir) {
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.insert(holderVariable, runtimeDir);
        m_process.setProcessEnvironment(environment);
        m_process.setProgram(QCoreApplication::applicationFilePath());
        m_process.start();
        if (!m_process.waitForStarted(holderTimeoutMs))
            return "the holder did not start: " + m_process.errorString();
        QByteArray output;
        while (!output.contains("ready\n")) {
            if (!m_process.waitForReadyRead(holderTimeoutMs))
                return "the holder did not get ready: " + QString::fromLocal8Bit(m_process.readAllStandardError());
            output += m_process.readAllStandardOutput();
        }
        return {};
    }

    qint64 pid() const { return m_process.processId(); }

    bool waitUntilGone() { return m_process.waitForFinished(holderTimeoutMs); }
    bool goneWithin(int milliseconds) { return m_process.waitForFinished(milliseconds); }

    void killHard() {
        m_process.kill();
        m_process.waitForFinished(holderTimeoutMs);
    }

    QProcess::ExitStatus exitStatus() const { return m_process.exitStatus(); }

private:
    QProcess m_process;
};

} // namespace

class LockTests : public QObject {
    Q_OBJECT

private slots:
    void acquireAndReleaseLeaveNothingBehind() {
        TempHome home;
        RunLock lock(home.paths);
        QVERIFY(lock.tryAcquire().state == RunLock::State::Acquired);
        QVERIFY(QFile::exists(home.paths.lockFile));
        QCOMPARE(modeOf(home.paths.runtimeDir), 0700);
        lock.describe("Fix grammar", "abc");
        QVERIFY(QFile::exists(home.paths.runFile));

        lock.release();
        QVERIFY(!QFile::exists(home.paths.lockFile));
        QVERIFY(!QFile::exists(home.paths.runFile));
        QVERIFY(lock.tryAcquire().state == RunLock::State::Acquired);
    }

    void destructorReleasesTheLock() {
        TempHome home;
        {
            RunLock lock(home.paths);
            QVERIFY(lock.tryAcquire().state == RunLock::State::Acquired);
            lock.describe("Fix grammar", "abc");
        }
        QVERIFY(!QFile::exists(home.paths.lockFile));
        QVERIFY(!QFile::exists(home.paths.runFile));
    }

    void describeWritesAPrivateRunFile() {
        TempHome home;
        RunLock lock(home.paths);
        QVERIFY(lock.tryAcquire().state == RunLock::State::Acquired);
        lock.describe("Fix grammar", QString());
        lock.describe("Fix grammar", "abc-123");

        QCOMPARE(modeOf(home.paths.runFile), 0600);
        const QJsonObject json = readJsonFile(home.paths.runFile);
        QCOMPARE(json.value("pid").toInteger(), QCoreApplication::applicationPid());
        QCOMPARE(json.value("action").toString(), QString("Fix grammar"));
        QCOMPARE(json.value("historyId").toString(), QString("abc-123"));
        // The run's own description is not a stale run.
        QVERIFY(!lock.takeStaleRun());
        QVERIFY(QFile::exists(home.paths.runFile));
    }

    void describeWithoutTheLockWritesNothing() {
        TempHome home;
        RunLock lock(home.paths);
        lock.describe("Fix grammar", "abc");
        QVERIFY(!QFile::exists(home.paths.runFile));
    }

    void releaseTwiceOrWithoutTheLockIsHarmless() {
        TempHome home;
        RunLock never(home.paths);
        never.release();

        RunLock lock(home.paths);
        QVERIFY(lock.tryAcquire().state == RunLock::State::Acquired);
        lock.describe("Fix grammar", "abc");
        // An object that never held the lock must not remove the holder's files.
        never.release();
        QVERIFY(QFile::exists(home.paths.lockFile));
        QVERIFY(QFile::exists(home.paths.runFile));

        lock.release();
        lock.release();
        QVERIFY(!QFile::exists(home.paths.lockFile));
    }

    void takeStaleRunReturnsNothingWithoutARunFile() {
        TempHome home;
        RunLock lock(home.paths);
        QVERIFY(!lock.takeStaleRun());
        QVERIFY(lock.tryAcquire().state == RunLock::State::Acquired);
        QVERIFY(!lock.takeStaleRun());
    }

    void uncreatableRuntimeFolderIsFailedNotBusy() {
        QTemporaryDir dir;
        QFile blocker(dir.path() + "/blocker");
        QVERIFY(blocker.open(QIODevice::WriteOnly));
        blocker.close();
        const Paths paths = pathsForRuntime(dir.path() + "/blocker/fixer");

        RunLock lock(paths);
        const RunLock::Attempt attempt = lock.tryAcquire();
        QVERIFY(attempt.state == RunLock::State::Failed);
        QVERIFY(!attempt.error.isEmpty());
        QCOMPARE(attempt.holder.pid, qint64(0));
        lock.release();
    }

    void lockFileWithoutAReadableOwnerIsFailedNotBusy() {
        TempHome home;
        QVERIFY(ensurePrivateDirectory(home.paths.runtimeDir).ok());
        QFile garbage(home.paths.lockFile);
        QVERIFY(garbage.open(QIODevice::WriteOnly));
        garbage.write("not a lock\n");
        garbage.close();

        RunLock lock(home.paths);
        const RunLock::Attempt attempt = lock.tryAcquire();
        QVERIFY(attempt.state == RunLock::State::Failed);
        QVERIFY(attempt.error.contains(home.paths.lockFile));
        QVERIFY(!runningRun(home.paths));
        const Result<bool> cancelled = cancelRunningRun(home.paths);
        QVERIFY(!cancelled.ok());
        QVERIFY(cancelled.error().code == ErrorCode::Internal);
    }

    void nothingIsReportedWhenNobodyRuns() {
        TempHome home;
        QVERIFY(!runningRun(home.paths));
        const Result<bool> cancelled = cancelRunningRun(home.paths);
        QVERIFY(cancelled.ok());
        QCOMPARE(cancelled.value(), false);
        // Looking does not create the runtime folder.
        QVERIFY(!QFile::exists(home.paths.runtimeDir));

        RunLock lock(home.paths);
        QVERIFY(lock.tryAcquire().state == RunLock::State::Acquired);
        lock.release();
        QVERIFY(!runningRun(home.paths));
        QCOMPARE(cancelRunningRun(home.paths).value(), false);
    }

    void busyNamesTheHolderInAnotherProcess() {
        TempHome home;
        Holder holder;
        const QString problem = holder.start(home.paths.runtimeDir);
        QVERIFY2(problem.isEmpty(), qPrintable(problem));

        RunLock lock(home.paths);
        const RunLock::Attempt attempt = lock.tryAcquire();
        QVERIFY(attempt.state == RunLock::State::Busy);
        QCOMPARE(attempt.holder.pid, holder.pid());
        QCOMPARE(attempt.holder.actionName, heldAction);
        QCOMPARE(attempt.holder.historyId, heldId);
        QVERIFY(!lock.takeStaleRun());

        const std::optional<RunInfo> running = runningRun(home.paths);
        QVERIFY(running);
        QCOMPARE(running->pid, holder.pid());
        QCOMPARE(running->actionName, heldAction);
        QCOMPARE(running->historyId, heldId);

        // Neither look took anything from the holder.
        QVERIFY(QFile::exists(home.paths.lockFile));
        QVERIFY(QFile::exists(home.paths.runFile));
        QVERIFY(lock.tryAcquire().state == RunLock::State::Busy);
        lock.release();
        QVERIFY(QFile::exists(home.paths.runFile));
    }

    void cancelRunningRunStopsTheHolder() {
        TempHome home;
        Holder holder;
        const QString problem = holder.start(home.paths.runtimeDir);
        QVERIFY2(problem.isEmpty(), qPrintable(problem));

        const Result<bool> cancelled = cancelRunningRun(home.paths);
        QVERIFY(cancelled.ok());
        QCOMPARE(cancelled.value(), true);
        QVERIFY(holder.waitUntilGone());
        QCOMPARE(holder.exitStatus(), QProcess::CrashExit);

        RunLock lock(home.paths);
        QVERIFY(lock.tryAcquire().state == RunLock::State::Acquired);
        // The caller's own lock is no run to cancel: it is never signalled.
        QCOMPARE(cancelRunningRun(home.paths).value(), false);
        lock.release();
        QCOMPARE(cancelRunningRun(home.paths).value(), false);
    }

    void killedHolderLeavesAStaleLockThatIsTakenOver() {
        TempHome home;
        Holder holder;
        const QString problem = holder.start(home.paths.runtimeDir);
        QVERIFY2(problem.isEmpty(), qPrintable(problem));
        const qint64 holderPid = holder.pid();
        holder.killHard();
        QVERIFY(QFile::exists(home.paths.lockFile));

        // A dead holder is nobody running, and the look leaves its
        // description for the next run.
        QVERIFY(!runningRun(home.paths));
        QVERIFY(QFile::exists(home.paths.runFile));

        RunLock lock(home.paths);
        QVERIFY(lock.tryAcquire().state == RunLock::State::Acquired);
        const std::optional<RunInfo> stale = lock.takeStaleRun();
        QVERIFY(stale);
        QCOMPARE(stale->pid, holderPid);
        QCOMPARE(stale->actionName, heldAction);
        QCOMPARE(stale->historyId, heldId);
        QVERIFY(!QFile::exists(home.paths.runFile));
        QVERIFY(!lock.takeStaleRun());
    }

    void lookingAtADeadHoldersLockChangesNothing() {
        // The look is read-only. Taking the lock over and giving it back, as
        // it once did, would make a hotkey pressed at that instant find it
        // busy.
        TempHome home;
        Holder holder;
        const QString problem = holder.start(home.paths.runtimeDir);
        QVERIFY2(problem.isEmpty(), qPrintable(problem));
        holder.killHard();
        const QByteArray before = fileBytes(home.paths.lockFile);
        QVERIFY(!before.isEmpty());

        QVERIFY(!runningRun(home.paths));
        const Result<bool> cancelled = cancelRunningRun(home.paths);
        QVERIFY(cancelled.ok());
        QCOMPARE(cancelled.value(), false);

        QCOMPARE(fileBytes(home.paths.lockFile), before);
        QVERIFY(QFile::exists(home.paths.runFile));
    }

    void lockNamingALiveProcessOfAnotherProgramIsNotARun() {
        // A pid is reused after a crash. Its new owner is not a run of Fixer
        // and must never get the signal `fixer cancel` sends.
        TempHome home;
        QVERIFY(ensurePrivateDirectory(home.paths.runtimeDir).ok());
        QProcess bystander;
        bystander.start("sleep", {"30"});
        QVERIFY(bystander.waitForStarted(holderTimeoutMs));
        QFile lockFile(home.paths.lockFile);
        QVERIFY(lockFile.open(QIODevice::WriteOnly));
        lockFile.write(QByteArray::number(bystander.processId()) + "\nfixer\n" +
                       QSysInfo::machineHostName().toUtf8() + "\n");
        lockFile.close();
        const QByteArray before = fileBytes(home.paths.lockFile);

        QVERIFY(!runningRun(home.paths));
        const Result<bool> cancelled = cancelRunningRun(home.paths);
        QVERIFY(cancelled.ok());
        QCOMPARE(cancelled.value(), false);
        QVERIFY(!bystander.waitForFinished(300));
        QCOMPARE(bystander.state(), QProcess::Running);
        // The look decided this by itself and left the file as it was.
        QCOMPARE(fileBytes(home.paths.lockFile), before);

        bystander.kill();
        bystander.waitForFinished(holderTimeoutMs);
    }

    void lockFileWithCarriageReturnsIsReadAsQtReadsIt() {
        // QLockFile reads its file as text; a lock that some tool rewrote
        // with CRLF line ends still names its live holder to both.
        TempHome home;
        Holder holder;
        const QString problem = holder.start(home.paths.runtimeDir);
        QVERIFY2(problem.isEmpty(), qPrintable(problem));
        QByteArray content = fileBytes(home.paths.lockFile);
        QVERIFY(content.count('\n') >= 5);
        content.replace("\n", "\r\n");
        QFile lockFile(home.paths.lockFile);
        QVERIFY(lockFile.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(lockFile.write(content), content.size());
        lockFile.close();

        const std::optional<RunInfo> running = runningRun(home.paths);
        QVERIFY(running);
        QCOMPARE(running->pid, holder.pid());
        QCOMPARE(running->actionName, heldAction);

        RunLock lock(home.paths);
        QVERIFY(lock.tryAcquire().state == RunLock::State::Busy);
    }

    void lockFromBeforeARestartNamesNoRun() {
        // Every process from before a restart is gone. Whoever has the pid
        // now is somebody else, even a process that is called fixer too, and
        // must never get the signal `fixer cancel` sends.
        TempHome home;
        QVERIFY(ensurePrivateDirectory(home.paths.runtimeDir).ok());
        Namesake namesake;
        QVERIFY(namesake.start());
        const QByteArray machine = QSysInfo::machineUniqueId();
        QVERIFY(writeLockFile(home.paths.lockFile, namesake.pid(), "fixer", machine,
                              "00000000-0000-4000-8000-000000000000"));

        QVERIFY(!runningRun(home.paths));
        const Result<bool> cancelled = cancelRunningRun(home.paths);
        QVERIFY(cancelled.ok());
        QCOMPARE(cancelled.value(), false);
        QVERIFY(!namesake.goneWithin(300));

        // The same record from this boot is believed, which shows that the
        // boot id is what decided it.
        QVERIFY(writeLockFile(home.paths.lockFile, namesake.pid(), "fixer", machine, QSysInfo::bootUniqueId()));
        const std::optional<RunInfo> running = runningRun(home.paths);
        QVERIFY(running);
        QCOMPARE(running->pid, namesake.pid());
    }

    void lockFromAnotherMachineIsNeverBelieved() {
        // A state folder on a shared disk: the pid means nothing here.
        // Without a machine id of its own (a bare container) Fixer can tell
        // machines apart only by their host names, as QLockFile does.
        if (QSysInfo::machineUniqueId().isEmpty())
            QSKIP("This machine has no machine id.");
        TempHome home;
        QVERIFY(ensurePrivateDirectory(home.paths.runtimeDir).ok());
        Namesake namesake;
        QVERIFY(namesake.start());
        QVERIFY(writeLockFile(home.paths.lockFile, namesake.pid(), "fixer", "0123456789abcdef0123456789abcdef",
                              QSysInfo::bootUniqueId()));

        QVERIFY(!runningRun(home.paths));
        const Result<bool> cancelled = cancelRunningRun(home.paths);
        QVERIFY(!cancelled.ok());
        QVERIFY(cancelled.error().code == ErrorCode::Internal);
        QVERIFY(!namesake.goneWithin(300));
    }

    void lockInAFolderOthersCanWriteIsNotBelieved() {
        // The runtime folder is private. One that others can write to could
        // hold a lock file somebody else put there, so its lock names no run
        // and nobody is signalled.
        TempHome home;
        Holder holder;
        const QString problem = holder.start(home.paths.runtimeDir);
        QVERIFY2(problem.isEmpty(), qPrintable(problem));
        QCOMPARE(::chmod(QFile::encodeName(home.paths.runtimeDir).constData(), 0777), 0);

        QVERIFY(!runningRun(home.paths));
        const Result<bool> cancelled = cancelRunningRun(home.paths);
        QVERIFY(!cancelled.ok());
        QVERIFY(cancelled.error().code == ErrorCode::Internal);
        QVERIFY(!holder.goneWithin(300));

        // Private again, the same lock is believed.
        QCOMPARE(::chmod(QFile::encodeName(home.paths.runtimeDir).constData(), 0700), 0);
        QVERIFY(runningRun(home.paths));
    }
};

int main(int argc, char **argv) {
    const QByteArray holderDir = qgetenv(holderVariable);
    if (!holderDir.isEmpty())
        return runHolder(argc, argv, QString::fromLocal8Bit(holderDir));

    QCoreApplication app(argc, argv);
    LockTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "lock_tests.moc"
