#pragma once

#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>

#include "jsonc.h"
#include "result.h"

namespace fixer {

// One thing the window does from the keyboard.
struct WindowCommand {
    QString name;             // "copy_result"; its setting is "key_copy_result"
    QStringList defaultKeys;  // Qt key sequences: "C", "Ctrl+D", "Shift+G", "?"
    QString description;      // an English sentence; the window translates it
};

// How the window looks and which keys drive it, from
// ~/.config/fixer/window.json. Like config.json the file is optional, every
// key in it is optional, and it may carry comments and trailing commas. The
// window reads it again whenever it changes, so an edit shows at once.
//
// This lives in the core, not beside the window's code, so that `fixer
// config` and `fixer doctor` can read the file without loading a graphics
// library. That is also why a color is checked here only for its shape; what
// it looks like is the window's business.
struct WindowConfig {
    QString fontFamily;       // font_family: a font's name; "auto" (empty here) is the system's monospace font
    int fontSize = 0;         // font_size in pixels, 6..72; "auto" (0 here) is Omarchy's text size
    int radius = -1;          // radius in pixels, 0..40; "auto" (-1 here) is Hyprland's window rounding
    int borderWidth = 1;      // border_width in pixels, 0..6
    int listWidth = 46;       // list_width in characters, 24..160
    int historyLimit = 1000;  // history_limit: how many of the newest operations are listed, 10..100000
    QString timeFormat = "HH:mm";  // time_format: today's operations, a Qt date format
    QString dateFormat = "d MMM";  // date_format: older ones
    QString detailFormat = "d MMMM yyyy, HH:mm:ss";  // detail_format: the selected operation, in full
    // color_<role>: "#rgb", "#rrggbb", or the name of a color in Omarchy's
    // colors.toml ("accent", "dark_foreground"), which then follows the theme.
    // A role that is not here ("auto" in the file) has its usual theme color.
    QMap<QString, QString> colors;
    // key_<command>: the key sequences of a command. A command that is not
    // here keeps its defaults; an empty list means it has no key.
    QMap<QString, QStringList> keys;

    // The key sequences of `command`: the ones set here, else its defaults.
    QStringList keysFor(const QString &command) const;

    // The commands in the order the window's help lists them.
    static const QList<WindowCommand> &commands();
    // "background", "foreground", "bright", "dim", "accent", "border",
    // "selection", "selection_text", "ok", "warning", "error".
    static const QStringList &colorRoles();
    // Whether `value` has the shape of a color setting.
    static bool isColorValue(const QString &value);

    // Reads and validates the file. A missing file gives the defaults. A file
    // that is not a JSON object, or a value of the wrong type or out of
    // range, is an error whose message names the key. Unknown keys are not
    // errors; they are appended to `unknownKeys` when it is given.
    static Result<WindowConfig> load(const QString &path, QStringList *unknownKeys = nullptr);

    // Every setting with what it means, its value here and its default.
    QList<SettingInfo> describe() const;
};

} // namespace fixer
