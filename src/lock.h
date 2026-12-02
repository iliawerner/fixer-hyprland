#pragma once

#include <QDateTime>
#include <QString>

#include <memory>
#include <optional>

#include "paths.h"
#include "result.h"

class QLockFile;

namespace fixer {

// The run that is in progress, as other fixer processes see it.
struct RunInfo {
    qint64 pid = 0;
    QString actionName;   // for the "Busy: <action>" notification; may be empty
    QString historyId;    // may be empty early in a run
};

// One run at a time. The lock is a QLockFile in the private runtime folder,
// as in Omasnap: never expired by age, taken with one non-blocking attempt,
// and a lock whose holder is dead is taken over. Beside it, run.json says what
// the holder is doing; it is written atomically and is only a description, the
// lock file is the truth.
//
// The methods are virtual so the runner's tests can replace the lock.
class RunLock {
public:
    explicit RunLock(const Paths &paths);
    virtual ~RunLock();

    enum class State {
        Acquired,
        Busy,     // a live process holds it; `holder` describes that run
        Failed,   // the runtime folder or the lock file cannot be used; `error` says why
    };
    struct Attempt {
        State state = State::Failed;
        RunInfo holder;
        QString error;
    };

    virtual Attempt tryAcquire();

    // After Acquired: the description left by a previous run that died without
    // releasing (its process is gone). Returned once and then removed. The
    // runner marks that run's history entry interrupted.
    virtual std::optional<RunInfo> takeStaleRun();

    // Publishes what this run is doing. Call again when the history id is known.
    virtual void describe(const QString &actionName, const QString &historyId);

    // Removes run.json and unlocks. Also done by the destructor.
    virtual void release();

protected:
    Paths m_paths;

private:
    std::unique_ptr<QLockFile> m_lock;
    bool m_held = false;
};

// For commands that do not run an action (cancel, doctor, history).

// The live run, or nothing. Read-only: it never takes the lock, not even for
// a moment, so a hotkey pressed at the same instant is never refused as busy.
// A lock is live when its file was written on this machine since it was last
// started, names a process that is alive and still is the program the lock
// recorded, and lies in a runtime folder that belongs to this user and that
// nobody else can write to. For machine, boot and process this follows the
// judgement QLockFile makes when a run takes the lock; it is stricter only
// about the folder and about a lock from another machine, which it never
// believes.
std::optional<RunInfo> runningRun(const Paths &paths);

// Asks the live run to stop by sending SIGTERM to the process that holds the
// lock, after checking that it is alive and really is the holder. True when a
// run was signalled, false when nothing was running. A process never signals
// itself: when the caller holds the lock, the result is false.
Result<bool> cancelRunningRun(const Paths &paths);

} // namespace fixer
