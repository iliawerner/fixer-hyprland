#include "services.h"

#include <QDir>
#include <QFileInfo>
#include <QMutexLocker>
#include <QStandardPaths>

#include <optional>

#include "cancel.h"
#include "clock.h"
#include "config.h"
#include "gemini.h"
#include "history.h"
#include "http.h"
#include "hyprland.h"
#include "lock.h"
#include "process.h"

// The folder of the fixer binary relative to the folder of the window
// program, set by the build ("../../bin" unless a package says otherwise).
#ifndef FIXER_BIN_RELATIVE_DIR
#define FIXER_BIN_RELATIVE_DIR "../../bin"
#endif

namespace fixer {

namespace {

bool isProgram(const QString &path) {
    const QFileInfo info(path);
    return info.isFile() && info.isExecutable();
}

} // namespace

SystemWindowServices::SystemWindowServices(Paths paths) : m_paths(std::move(paths)) {}

SecretLookup SystemWindowServices::lookupKey() {
    SystemProcessRunner runner;
    return KeyringSecretStore(runner).lookup();
}

VoidResult SystemWindowServices::storeKey(const QString &key) {
    SystemProcessRunner runner;
    return KeyringSecretStore(runner).store(key);
}

Result<QStringList> SystemWindowServices::listModels(const QString &key) {
    QtHttpTransport transport;
    GeminiClient client(transport, GeminiClient::baseUrlFromEnvironment());
    CancelToken token;
    {
        const QMutexLocker locker(&m_mutex);
        if (m_stopped)
            return Error{ErrorCode::Cancelled, "The request was cancelled.", {}};
        m_requests << &token;
    }
    Result<QStringList> models = client.listModels(key, &token);
    {
        const QMutexLocker locker(&m_mutex);
        m_requests.removeOne(&token);
    }
    return models;
}

VoidResult SystemWindowServices::copyText(const QByteArray &utf8) {
    SystemProcessRunner runner;
    // Plain, not sensitive: the user asked for it, so a clipboard manager may
    // keep it like any other copy. wl-copy leaves a process behind that keeps
    // serving the text after this window is gone.
    return HyprlandDesktop(runner, Config{}).setClipboardText(utf8, ClipboardMark::Plain);
}

bool SystemWindowServices::start(const QString &program, const QStringList &arguments) {
    SystemProcessRunner runner;
    return runner.startDetached(program, arguments);
}

Result<bool> SystemWindowServices::cancelRun() {
    return cancelRunningRun(m_paths);
}

void SystemWindowServices::tidyHistory() {
    SystemClock clock;
    HistoryStore store(m_paths.historyDir, clock);
    const std::optional<RunInfo> live = runningRun(m_paths);
    if (!live)
        store.markInterrupted({});
    else if (!live->historyId.isEmpty())
        store.markInterrupted(live->historyId);
    // A live run without an id yet may be about to write its first entry;
    // marking anything now could mark that one, so nothing is marked.

    // Entries are deleted by the retention the user set. When config.json has
    // a mistake, or leaves the retention in doubt (retentionIsKnown()), nobody
    // knows what that is, and nothing is deleted.
    const Result<Config> config = Config::load(m_paths.configFile);
    if (config.ok() && retentionIsKnown(config.value(), m_paths.configFile, clock.now()))
        store.purgeExpired(config.value().retentionDays);
}

void SystemWindowServices::stopRequests() {
    const QMutexLocker locker(&m_mutex);
    m_stopped = true;
    // Each token lives on the thread that waits for its answer; cancel() is
    // delivered to it there, through that thread's own event loop. The lock is
    // held, so no token can go away while it is being told.
    for (CancelToken *request : std::as_const(m_requests))
        QMetaObject::invokeMethod(request, &CancelToken::cancel, Qt::QueuedConnection);
}

QString findFixerProgram(const QString &windowFolder, const QProcessEnvironment &environment) {
    const QString named = environment.value("FIXER_PROGRAM");
    // Absolute: QProcess looks a bare name up on PATH, and ./fixer cleaned to
    // "fixer" would start whatever fixer is installed instead of this one.
    if (!named.isEmpty())
        return isProgram(named) ? QFileInfo(named).absoluteFilePath() : QString();
    if (!windowFolder.isEmpty()) {
        for (const QString &folder : {windowFolder, windowFolder + '/' + FIXER_BIN_RELATIVE_DIR}) {
            if (isProgram(folder + "/fixer"))
                return QDir::cleanPath(QFileInfo(folder + "/fixer").absoluteFilePath());
        }
    }
    return QStandardPaths::findExecutable("fixer");
}

} // namespace fixer
