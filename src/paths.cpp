#include "paths.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>

#include <cerrno>

#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "textutil.h"

namespace fixer {

namespace {

constexpr int maxDetailChars = 200;

// The value of an XDG variable, or `fallback` when it is unset or relative:
// the XDG specification tells programs to ignore a relative path, and a
// relative one would make Fixer's files depend on the folder a hotkey
// happened to start in.
QString absoluteOr(const QProcessEnvironment &environment, const QString &name, const QString &fallback) {
    const QString value = environment.value(name);
    return QDir::isAbsolutePath(value) ? QDir::cleanPath(value) : fallback;
}

Error folderError(const QString &sentence, const QString &path, const QString &detail) {
    return Error{ErrorCode::Internal, sentence.arg(path), singleLine(detail, maxDetailChars)};
}

Error fileError(const QString &path, const QString &detail) {
    return Error{ErrorCode::Internal, QString("The file %1 could not be written.").arg(path),
                 singleLine(detail, maxDetailChars)};
}

} // namespace

Paths Paths::fromEnvironment(const QProcessEnvironment &environment) {
    // HOME gets the same rule as the XDG variables, for the same reason.
    const QString home = absoluteOr(environment, "HOME", QDir::homePath());

    Paths paths;
    paths.configDir = absoluteOr(environment, "XDG_CONFIG_HOME", home + "/.config") + "/fixer";
    paths.actionsDir = paths.configDir + "/actions";
    paths.configFile = paths.configDir + "/config.json";
    paths.windowConfigFile = paths.configDir + "/window.json";
    paths.catalogsDir = paths.configDir + "/i18n";
    paths.windowDir = paths.configDir + "/window";

    paths.stateDir = absoluteOr(environment, "XDG_STATE_HOME", home + "/.local/state") + "/fixer";
    paths.historyDir = paths.stateDir + "/history";
    paths.disclosedFile = paths.stateDir + "/disclosed";

    // Without a runtime folder the lock lives beside the history, in a
    // folder only this user can reach. Never in the shared tmp: there another
    // user could create the folder first, and a lock file planted in it could
    // point `fixer cancel` at a process of this user.
    const QString runtimeHome = absoluteOr(environment, "XDG_RUNTIME_DIR", QString());
    paths.runtimeDir = runtimeHome.isEmpty() ? paths.stateDir + "/run" : runtimeHome + "/fixer";
    paths.lockFile = paths.runtimeDir + "/run.lock";
    paths.runFile = paths.runtimeDir + "/run.json";
    return paths;
}

VoidResult ensurePrivateDirectory(const QString &path) {
    if (path.isEmpty())
        return Error{ErrorCode::Internal, "A private folder needs a path.", {}};
    // Without a trailing slash, so lstat() below looks at a link itself.
    const QString folder = QDir::cleanPath(path);
    if (!QDir().mkpath(folder))
        return folderError("The folder %1 could not be created.", folder, {});

    const QByteArray native = QFile::encodeName(folder);
    struct stat entry {};
    struct stat target {};
    if (::lstat(native.constData(), &entry) != 0 || ::stat(native.constData(), &target) != 0)
        return folderError("The folder %1 could not be examined.", folder, qt_error_string(errno));
    if (!S_ISDIR(target.st_mode))
        return folderError("%1 is not a folder.", folder, {});

    // Both the entry and what it leads to must be ours. A folder, or a link
    // to one of our own folders, that someone else planted in a shared tmp is
    // refused before anything about it is changed. The user's own link (a
    // dotfiles setup) is accepted.
    const uid_t user = ::geteuid();
    if (entry.st_uid != user || target.st_uid != user)
        return folderError("The folder %1 belongs to another user.", folder, {});

    if ((target.st_mode & 07777) != 0700 && ::chmod(native.constData(), 0700) != 0)
        return folderError("The folder %1 could not be made private.", folder, qt_error_string(errno));
    return success();
}

VoidResult writeFileAtomically(const QString &path, const QByteArray &content, bool privateFile) {
    const QString parent = QFileInfo(path).absolutePath();
    if (!QFileInfo::exists(parent)) {
        // A private file in a folder that everyone can list would still give
        // away its name and time, so its new folder is private as well.
        if (privateFile) {
            const VoidResult made = ensurePrivateDirectory(parent);
            if (!made.ok())
                return made.error();
        } else if (!QDir().mkpath(parent)) {
            return fileError(path, "The folder could not be created.");
        }
    }

    QSaveFile file(path);
    // Never write into the old file directly: a half-written settings or
    // history file is worse than a failed save.
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly))
        return fileError(path, file.errorString());
    // Before the first byte: QSaveFile gives its temporary file the old
    // file's permissions, or the umask's, and the content must never be
    // readable by others, not even until the rename.
    if (privateFile && !file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner)) {
        const QString reason = file.errorString();
        file.cancelWriting();
        return fileError(path, reason);
    }
    if (file.write(content) != content.size()) {
        const QString reason = file.errorString();
        file.cancelWriting();
        return fileError(path, reason);
    }
    if (!file.commit())
        return fileError(path, file.errorString());
    return success();
}

} // namespace fixer
