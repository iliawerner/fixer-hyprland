#include "binds.h"

#include <QDir>
#include <QStandardPaths>

namespace fixer {

namespace {

// The user picks the key; Fixer cannot know which combinations are free.
const QString keyCombination = "SUPER + ALT + <KEY>";

// A Lua double-quoted string literal. A line break is kept as \n so a name
// stays readable, and any other control character is dropped, because none of
// them belongs in a notification title or a keybinding description.
QString luaString(const QString &text) {
    QString escaped;
    escaped.reserve(text.size() + 2);
    escaped += '"';
    for (const QChar character : text) {
        if (character == '\\' || character == '"') {
            escaped += '\\';
            escaped += character;
        } else if (character == '\n') {
            escaped += "\\n";
        } else if (character.category() != QChar::Other_Control) {
            escaped += character;
        }
    }
    escaped += '"';
    return escaped;
}

QString bindLine(BindStyle style, const QString &description, const QString &command) {
    if (style == BindStyle::Omarchy)
        return QString("o.bind(%1, %2, %3)").arg(luaString(keyCombination), luaString(description), luaString(command));
    return QString("hl.bind(%1, hl.dsp.exec_cmd(%2))").arg(luaString(keyCombination), luaString(command));
}

// The folders of PATH as `environment` has it. An empty list must never reach
// QStandardPaths::findExecutable(), which would then search the PATH of this
// process instead of the given one.
bool hasProgram(const QString &program, const QProcessEnvironment &environment) {
    const QStringList folders = environment.value("PATH").split(QDir::listSeparator(), Qt::SkipEmptyParts);
    return !folders.isEmpty() && !QStandardPaths::findExecutable(program, folders).isEmpty();
}

} // namespace

BindStyle detectBindStyle(const QProcessEnvironment &environment) {
    if (!environment.value("OMARCHY_PATH").isEmpty() || hasProgram("omarchy", environment))
        return BindStyle::Omarchy;
    return BindStyle::Hyprland;
}

QStringList bindLines(const QList<Action> &actions, BindStyle style) {
    QStringList lines;
    for (const Action &action : actions) {
        if (action.enabled)
            lines << bindLine(style, "Fixer: " + action.name, "fixer run " + action.file);
    }
    lines << bindLine(style, "Fixer: cancel", "fixer cancel");
    return lines;
}

QStringList bindInstructions(BindStyle style) {
    if (style == BindStyle::Omarchy) {
        return {
            "-- Paste these lines into ~/.config/hypr/bindings.lua and replace <KEY> in each with a free key.",
            "-- See the combinations already taken with: omarchy menu keybindings --print",
            "-- Alt+Space, the right Alt and Ctrl+Alt+Space belong to dictation on Omarchy.",
            "-- Afterwards run hyprctl reload, then hyprctl configerrors to check for mistakes.",
        };
    }
    return {
        "-- Paste these lines into your hyprland.lua and replace <KEY> in each with a free key.",
        "-- Afterwards run hyprctl reload, then hyprctl configerrors to check for mistakes.",
    };
}

} // namespace fixer
