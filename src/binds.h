#pragma once

#include <QList>
#include <QProcessEnvironment>
#include <QStringList>

#include "actions.h"

namespace fixer {

enum class BindStyle {
    Omarchy,  // o.bind("SUPER + ALT + G", "Fixer: Fix grammar", "fixer run fix-grammar")
    Hyprland, // the plain Hyprland Lua configuration, without Omarchy's helper
};

// Omarchy when OMARCHY_PATH is set or the omarchy command exists, else Hyprland.
BindStyle detectBindStyle(const QProcessEnvironment &environment = QProcessEnvironment::systemEnvironment());

// `fixer binds`: one ready-to-paste line per enabled action and one for
// `fixer cancel`, each with a placeholder key the user replaces. Fixer never
// edits the compositor's configuration itself. Action names are escaped for a
// Lua string.
QStringList bindLines(const QList<Action> &actions, BindStyle style);

// The comment lines printed above them: which file to paste into, how to see
// taken combinations, how to reload and check for errors.
QStringList bindInstructions(BindStyle style);

} // namespace fixer
