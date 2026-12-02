#pragma once

#include <QProcessEnvironment>
#include <QString>

#include "process.h"

namespace fixer {

// The window is a program of its own, fixer-window, started by `fixer open`.
// It is not part of the fixer binary because a hotkey starts that binary on
// every press: with Qt Quick linked in, each start loaded 26 more libraries
// and took about 10 ms longer on the machine this was measured on. One
// package installs both, and the user only ever types `fixer`.

// The name of the window program and of its Wayland app id's desktop file.
inline constexpr char windowProgramName[] = "fixer-window";
inline constexpr char windowAppId[] = "fixer";

// Where the window program is, or empty when this copy of Fixer has none:
//
//   $FIXER_WINDOW                                 when set: a test or a development build names it
//   <binary's folder>/fixer-window                a build tree
//   <binary's folder>/<relative folder>/fixer-window   an installed copy; the relative folder is fixed
//                                                 when Fixer is built ("../lib/fixer" in a package)
//
// Only a file that can be executed counts.
QString findWindowProgram(const QString &binaryFolder,
                          const QProcessEnvironment &environment = QProcessEnvironment::systemEnvironment());

// The Hyprland address of a Fixer window that is already open, or empty: there
// is none, this is not a Hyprland session, or hyprctl did not answer. Asks
// `hyprctl clients -j` and looks for the window class "fixer".
QString openWindowAddress(ProcessRunner &runner,
                          const QProcessEnvironment &environment = QProcessEnvironment::systemEnvironment(),
                          const QString &hyprctl = "hyprctl");

// Asks Hyprland to give that window the focus, the way Omarchy's own
// launch-or-focus does. True when Hyprland said ok.
bool focusWindow(ProcessRunner &runner, const QString &address, const QString &hyprctl = "hyprctl");

// The expression focusWindow() dispatches. `address` must be a valid address.
QString focusExpression(const QString &address);

} // namespace fixer
