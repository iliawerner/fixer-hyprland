#pragma once

#include <QByteArray>
#include <QList>
#include <QMutex>
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>

#include "paths.h"
#include "result.h"
#include "secrets.h"

namespace fixer {

class CancelToken;

// Everything the window does outside its own process: the keyring, Gemini,
// the clipboard, other programs, the run that is in progress. Each call
// blocks and may be made from any thread, which is how the window uses them
// (see Background); nothing here touches the window. Tests replace the lot.
class WindowServices {
public:
    virtual ~WindowServices() = default;

    virtual SecretLookup lookupKey() = 0;
    virtual VoidResult storeKey(const QString &key) = 0;
    // The models the key may use: the test of a key, as `fixer key check`.
    virtual Result<QStringList> listModels(const QString &key) = 0;
    // Puts text on the clipboard so that it stays there after the window is
    // closed.
    virtual VoidResult copyText(const QByteArray &utf8) = 0;
    // Starts a program that outlives the window. False when it did not start.
    virtual bool start(const QString &program, const QStringList &arguments) = 0;
    // Asks the run in progress to stop. True when one was signalled.
    virtual Result<bool> cancelRun() = 0;
    // What every fixer command does first: marks runs that died as
    // interrupted and deletes entries past their retention.
    virtual void tidyHistory() = 0;
    // Called from the window's thread when it closes: a request on its way to
    // Gemini is given up, so closing never waits for the network.
    virtual void stopRequests() = 0;
};

// The real ones, built from the same classes the commands use: secret-tool,
// the Gemini client, wl-copy. Every call makes what it needs on the thread it
// is called from, so no object is ever shared between threads.
class SystemWindowServices final : public WindowServices {
public:
    explicit SystemWindowServices(Paths paths);

    SecretLookup lookupKey() override;
    VoidResult storeKey(const QString &key) override;
    Result<QStringList> listModels(const QString &key) override;
    VoidResult copyText(const QByteArray &utf8) override;
    bool start(const QString &program, const QStringList &arguments) override;
    Result<bool> cancelRun() override;
    void tidyHistory() override;
    void stopRequests() override;

private:
    Paths m_paths;
    QMutex m_mutex;
    QList<CancelToken *> m_requests;    // the requests in flight, guarded by m_mutex
    bool m_stopped = false;             // the window is closing: no new request starts
};

// The fixer program this window belongs to, for `fixer retry`: $FIXER_PROGRAM
// when set, else beside the window program (a build tree), else where an
// installed copy has it, else the first one on PATH. Empty when there is none.
QString findFixerProgram(const QString &windowFolder,
                         const QProcessEnvironment &environment = QProcessEnvironment::systemEnvironment());

} // namespace fixer
