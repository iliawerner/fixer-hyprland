#pragma once

#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QString>
#include <QStringList>

namespace fixer {

// Makes `watcher` watch `paths` and nothing else.
//
// A path that does not exist yet is replaced by the nearest folder above it
// that does: creating the missing piece changes that folder, the watcher
// fires, and the caller, who calls this again after every change, then
// watches the new piece itself. Calling it again after every change also
// covers the way editors and Omarchy save, which is to replace a file rather
// than write into it, and that drops the file from the watch.
inline void watchPaths(QFileSystemWatcher &watcher, const QStringList &paths) {
    const QStringList watched = watcher.files() + watcher.directories();
    if (!watched.isEmpty())
        watcher.removePaths(watched);
    QStringList wanted;
    for (QString path : paths) {
        while (!path.isEmpty() && path != "/" && !QFileInfo::exists(path))
            path = QFileInfo(path).absolutePath();
        if (!path.isEmpty() && QFileInfo::exists(path) && !wanted.contains(path))
            wanted << path;
    }
    if (!wanted.isEmpty())
        watcher.addPaths(wanted);
}

} // namespace fixer
