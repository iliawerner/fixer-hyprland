#include "lock.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QLockFile>
#include <QSysInfo>

#include <cerrno>
#include <climits>

#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "textutil.h"

namespace fixer {

namespace {

constexpr int maxDetailChars = 200;

// A process exists when kill() with signal 0 reaches it. EPERM still means it
// exists: it belongs to someone else, and its lock must not be stolen. A pid
// of 0 or below would address a process group, so it never counts.
bool isAlive(qint64 pid) {
    if (pid <= 0)
        return false;
    return ::kill(pid_t(pid), 0) == 0 || errno == EPERM;
}

// What run.json says, or nothing when it is missing or not ours to read.
std::optional<RunInfo> readRunFile(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return std::nullopt;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll());
    if (!document.isObject())
        return std::nullopt;
    const QJsonObject object = document.object();
    RunInfo info;
    info.pid = object.value("pid").toInteger();
    info.actionName = object.value("action").toString();
    info.historyId = object.value("historyId").toString();
    return info;
}

// The holder as other processes see it: the pid comes from the lock file,
// which is the truth; run.json only adds what that pid is doing, and only
// when it was written by that same process.
RunInfo describeHolder(qint64 pid, const QString &runFile) {
    RunInfo holder;
    holder.pid = pid;
    const std::optional<RunInfo> described = readRunFile(runFile);
    if (described && described->pid == pid) {
        holder.actionName = described->actionName;
        holder.historyId = described->historyId;
    }
    return holder;
}

RunLock::Attempt failed(const QString &reason) {
    RunLock::Attempt attempt;
    attempt.state = RunLock::State::Failed;
    attempt.error = reason;
    return attempt;
}

QString lockErrorReason(QLockFile::LockError error, const QString &path) {
    switch (error) {
    case QLockFile::PermissionError:
        return QString("The lock file %1 could not be created: permission denied.").arg(path);
    case QLockFile::NoError:
    case QLockFile::LockFailedError:
    case QLockFile::UnknownError:
        break;
    }
    return QString("The lock file %1 could not be used.").arg(path);
}

// One non-blocking attempt at the lock, as Omasnap takes it. A lock whose
// holder is dead is removed and tried once more; a lock held by a live
// process is Busy; anything else is Failed, because reporting a broken lock
// as Busy would tell the user a run is going on when none can ever start.
RunLock::Attempt takeLock(QLockFile &lock, const Paths &paths) {
    // Two rounds: the second follows the removal of a dead holder's lock, or a
    // lock file whose owner could not be read because it was being written or
    // removed at that very moment.
    for (int round = 0; round < 2; ++round) {
        if (lock.tryLock(0)) {
            RunLock::Attempt attempt;
            attempt.state = RunLock::State::Acquired;
            return attempt;
        }
        if (lock.error() != QLockFile::LockFailedError)
            return failed(lockErrorReason(lock.error(), paths.lockFile));

        qint64 pid = 0;
        QString hostname;
        QString application;
        if (!lock.getLockInfo(&pid, &hostname, &application) || pid <= 0)
            continue;
        if (isAlive(pid)) {
            RunLock::Attempt attempt;
            attempt.state = RunLock::State::Busy;
            attempt.holder = describeHolder(pid, paths.runFile);
            return attempt;
        }
        if (!lock.removeStaleLockFile())
            return failed(QString("The stale lock file %1 could not be removed.").arg(paths.lockFile));
    }
    return failed(QString("The lock file %1 is held, but its owner could not be identified.").arg(paths.lockFile));
}

std::unique_ptr<QLockFile> newLockFile(const QString &path) {
    auto lock = std::make_unique<QLockFile>(path);
    // Never expired by age: a run may legitimately take as long as the
    // request allows, and only a dead holder makes a lock stale.
    lock->setStaleLockTime(0);
    return lock;
}

// What another command finds when it looks at the lock without keeping it.
struct Probe {
    enum class Kind { Free, Held, Failed } kind = Kind::Free;
    RunInfo holder;
    QString error;
};

// Whether `path` is a folder whose lock file can be believed: a real folder
// of this user that nobody else can write to. ensurePrivateDirectory() makes
// it so before a run takes the lock. A probe only looks, and a folder that
// someone else owns, or could have written a lock file into, is no evidence
// of a run and must never lead to a signal.
bool isPrivateFolder(const QString &path) {
    const QByteArray native = QFile::encodeName(QDir::cleanPath(path));
    struct stat entry {};
    struct stat target {};
    if (::lstat(native.constData(), &entry) != 0 || ::stat(native.constData(), &target) != 0)
        return false;
    const uid_t user = ::geteuid();
    return S_ISDIR(target.st_mode) && entry.st_uid == user && target.st_uid == user && (target.st_mode & 0022) == 0;
}

// The file name of the program a process runs, read the way QLockFile reads
// it when it records a holder. Empty when it cannot be read: the process is
// gone, or it is not this user's.
QString programOf(qint64 pid) {
    const QByteArray link = "/proc/" + QByteArray::number(pid) + "/exe";
    char buffer[PATH_MAX];
    const ssize_t length = ::readlink(link.constData(), buffer, sizeof buffer);
    if (length <= 0)
        return {};
    QByteArray target(buffer, qsizetype(length));
    // The kernel's mark for a program whose file was replaced, as an update does.
    static const QByteArray deleted(" (deleted)");
    if (target.endsWith(deleted))
        target.chop(deleted.size());
    return QFileInfo(QFile::decodeName(target)).fileName();
}

// Whether `pid` is alive and still the program that wrote the lock. A pid is
// reused after a crash, and its new owner is not a run of Fixer: it must not
// be reported as one, and above all it must not be sent a signal.
bool isLiveHolder(qint64 pid, const QString &recordedProgram) {
    if (!isAlive(pid))
        return false;
    const QString program = programOf(pid);
    return !program.isEmpty() && program == QFileInfo(recordedProgram).fileName();
}

// What a lock file says about its holder, as QLockFile writes it: the pid,
// the program's file name, the host name, the machine id and the boot id, one
// on each line.
struct LockRecord {
    qint64 pid = 0;
    QString program;
    QString hostName;
    QByteArray machineId;
    QByteArray bootId;
};

// The record in the lock file, or nothing when it is not one: missing, empty,
// being written at this very moment, or left broken by a crash.
std::optional<LockRecord> readLockFile(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return std::nullopt;
    QList<QByteArray> lines = file.read(4096).split('\n');
    // QLockFile reads the file as text, which drops a carriage return before
    // the line break; the same here, so both read one file the same way.
    for (QByteArray &line : lines)
        if (line.endsWith('\r'))
            line.chop(1);
    LockRecord record;
    bool isNumber = false;
    record.pid = lines.value(0).trimmed().toLongLong(&isNumber);
    if (!isNumber || record.pid <= 0)
        return std::nullopt;
    record.program = QString::fromUtf8(lines.value(1));
    record.hostName = QString::fromUtf8(lines.value(2));
    record.machineId = lines.value(3);
    record.bootId = lines.value(4);
    return record;
}

// Whether the lock was written on this machine, judged as QLockFile judges
// it: by the machine id when both sides know theirs, else by the host name.
bool isFromThisMachine(const LockRecord &record) {
    const QByteArray machineId = QSysInfo::machineUniqueId();
    if (!record.machineId.isEmpty() && !machineId.isEmpty())
        return record.machineId == machineId;
    return record.hostName.isEmpty() || record.hostName == QSysInfo::machineHostName();
}

// Whether the lock was written since this machine was last started. A pid in
// a lock from before a restart names nobody: every process of that time is
// gone, and whoever has the number now is somebody else. A record without a
// boot id cannot be judged this way and is left to the checks that follow. A
// record with one is believed only when it equals ours, as in QLockFile: when
// this machine cannot tell its own boot id, the lock is not believed, which is
// the side on which nobody gets a signal.
bool isFromThisBoot(const LockRecord &record) {
    return record.bootId.isEmpty() || record.bootId == QSysInfo::bootUniqueId();
}

// Read-only: the lock is never taken, not even for a moment. A probe that
// took it would make a hotkey pressed at that instant answer "Busy", and
// would turn one probing process into the target of another's `fixer cancel`.
// It believes a lock exactly when QLockFile would not call it stale.
Probe probe(const Paths &paths) {
    // Without the folder or the lock file nobody can be running, and a
    // command such as `fixer doctor` should not create them just to look.
    if (!QFileInfo::exists(paths.lockFile))
        return Probe{};
    if (!isPrivateFolder(paths.runtimeDir))
        return Probe{Probe::Kind::Failed, {},
                     QString("The folder %1 is not a private folder of this user.").arg(paths.runtimeDir)};

    const std::optional<LockRecord> record = readLockFile(paths.lockFile);
    if (!record)
        return Probe{Probe::Kind::Failed, {},
                     QString("The lock file %1 is held, but its owner could not be identified.").arg(paths.lockFile)};
    // A lock written on another machine (a state folder on a shared disk)
    // says nothing this machine can check. No run is reported, and above all
    // nobody here is sent a signal on its word.
    if (!isFromThisMachine(*record))
        return Probe{Probe::Kind::Failed, {},
                     QString("The lock file %1 was written on another machine.").arg(paths.lockFile)};
    // A lock from before a restart, or one whose holder is dead, is nobody
    // running. The lock and its run.json are left for the next run, which
    // takes the lock over and reads the description.
    if (!isFromThisBoot(*record) || !isLiveHolder(record->pid, record->program))
        return Probe{};
    return Probe{Probe::Kind::Held, describeHolder(record->pid, paths.runFile), {}};
}

} // namespace

RunLock::RunLock(const Paths &paths) : m_paths(paths) {}

RunLock::~RunLock() {
    // Qualified on purpose: a subclass's release() is gone by now, and only
    // what this object itself holds may be released.
    RunLock::release();
}

RunLock::Attempt RunLock::tryAcquire() {
    if (m_held) {
        Attempt attempt;
        attempt.state = State::Acquired;
        return attempt;
    }
    const VoidResult folder = ensurePrivateDirectory(m_paths.runtimeDir);
    if (!folder.ok())
        return failed(folder.error().message);

    std::unique_ptr<QLockFile> lock = newLockFile(m_paths.lockFile);
    Attempt attempt = takeLock(*lock, m_paths);
    if (attempt.state == State::Acquired) {
        m_lock = std::move(lock);
        m_held = true;
    }
    return attempt;
}

std::optional<RunInfo> RunLock::takeStaleRun() {
    if (!m_held || !QFileInfo::exists(m_paths.runFile))
        return std::nullopt;
    const std::optional<RunInfo> stale = readRunFile(m_paths.runFile);
    // Our own description is not a stale run: describe() may already have
    // been called by the time someone asks.
    if (stale && stale->pid == QCoreApplication::applicationPid())
        return std::nullopt;
    QFile::remove(m_paths.runFile);
    // A run.json that cannot be read describes nothing worth reporting.
    if (!stale || stale->pid <= 0)
        return std::nullopt;
    return stale;
}

void RunLock::describe(const QString &actionName, const QString &historyId) {
    // Only the holder may speak for the running run.
    if (!m_held)
        return;
    QJsonObject object;
    object.insert("pid", QCoreApplication::applicationPid());
    object.insert("action", actionName);
    object.insert("historyId", historyId);
    // A description that cannot be written costs only the action name in a
    // "Busy" notification of another process; the run goes on without it.
    (void)writeFileAtomically(m_paths.runFile, QJsonDocument(object).toJson(QJsonDocument::Compact), true);
}

void RunLock::release() {
    if (!m_held)
        return;
    // run.json goes first, while the lock is still ours, so it can never
    // remove the description written by the next holder.
    QFile::remove(m_paths.runFile);
    m_lock->unlock();
    m_lock.reset();
    m_held = false;
}

std::optional<RunInfo> runningRun(const Paths &paths) {
    const Probe found = probe(paths);
    if (found.kind != Probe::Kind::Held)
        return std::nullopt;
    return found.holder;
}

Result<bool> cancelRunningRun(const Paths &paths) {
    const Probe found = probe(paths);
    switch (found.kind) {
    case Probe::Kind::Free:
        return false;
    case Probe::Kind::Failed:
        return Error{ErrorCode::Internal, "Fixer could not check whether a run is in progress.",
                     singleLine(found.error, maxDetailChars)};
    case Probe::Kind::Held:
        break;
    }
    // A process that holds the lock itself has no other run to cancel, and
    // SIGTERM would only end the caller.
    if (found.holder.pid == QCoreApplication::applicationPid())
        return false;
    if (::kill(pid_t(found.holder.pid), SIGTERM) == 0)
        return true;
    const int reason = errno;
    // The run ended between the check and the signal: nothing is running now.
    if (reason == ESRCH)
        return false;
    return Error{ErrorCode::Internal, "The running fixer process could not be stopped.",
                 singleLine(qt_error_string(reason), maxDetailChars)};
}

} // namespace fixer
