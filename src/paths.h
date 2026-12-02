#pragma once

#include <QProcessEnvironment>
#include <QString>

#include "result.h"

namespace fixer {

// Where Fixer keeps its files. Computed from the environment by hand rather
// than through QStandardPaths, so the layout is the documented one on every
// system and a test only has to set XDG_CONFIG_HOME, XDG_STATE_HOME and
// XDG_RUNTIME_DIR to stay out of the developer's own files.
struct Paths {
    QString configDir;    // $XDG_CONFIG_HOME/fixer, default ~/.config/fixer
    QString actionsDir;   // <configDir>/actions
    QString configFile;   // <configDir>/config.json
    QString windowConfigFile; // <configDir>/window.json: how the window looks and its keys
    QString catalogsDir;  // <configDir>/i18n: the user's own wording and translations, <language>.json
    QString windowDir;    // <configDir>/window: the user's own copy of the window's QML, when there is one
    QString stateDir;     // $XDG_STATE_HOME/fixer, default ~/.local/state/fixer
    QString historyDir;   // <stateDir>/history
    QString disclosedFile; // <stateDir>/disclosed: the first-request note was shown
    QString runtimeDir;   // $XDG_RUNTIME_DIR/fixer, or <stateDir>/run without one: never a shared temporary folder
    QString lockFile;     // <runtimeDir>/run.lock
    QString runFile;      // <runtimeDir>/run.json: pid, action and history id of the running run

    static Paths fromEnvironment(const QProcessEnvironment &environment = QProcessEnvironment::systemEnvironment());
};

// Creates the directory and its parents and makes it private to the user
// (0700). Fails when it exists with another owner, so a planted directory in a
// shared tmp is never trusted.
VoidResult ensurePrivateDirectory(const QString &path);

// Writes a whole file through QSaveFile: the old content stays until the new
// one is complete. New files are created 0600 when `privateFile` is set.
VoidResult writeFileAtomically(const QString &path, const QByteArray &content, bool privateFile);

} // namespace fixer
