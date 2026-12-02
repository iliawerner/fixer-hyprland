#include "windowconfig.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>

#include <cmath>
#include <optional>

namespace fixer {

namespace {

const QString automatic = "auto";
constexpr int maxFontNameChars = 100;
constexpr int maxFormatChars = 40;
constexpr int maxKeyChars = 40;
constexpr int maxKeysPerCommand = 8;

QString colorKey(const QString &role) { return "color_" + role; }
QString commandKey(const QString &command) { return "key_" + command; }

const QStringList &plainKeys() {
    static const QStringList keys{
        "font_family", "font_size", "radius", "border_width", "list_width", "history_limit", "time_format",
        "date_format", "detail_format",
    };
    return keys;
}

QString roleDescription(const QString &role) {
    static const QMap<QString, QString> descriptions{
        {"background", "The window's background."},
        {"foreground", "Ordinary text."},
        {"bright", "Titles and the text of the selected operation's panes."},
        {"dim", "Secondary text: hints, the first line of a source, an empty pane."},
        {"accent", "The focused pane's frame, key names and the cursor."},
        {"border", "The frames of panes that do not have the focus."},
        {"selection", "The background of the selected operation and of selected text."},
        {"selection_text", "Text on that background."},
        {"ok", "A result that was pasted."},
        {"warning", "A result that waits on the clipboard, an interrupted run, a notice."},
        {"error", "A failed run and error messages."},
    };
    return descriptions.value(role);
}

// A printable line without control characters: something that can be shown
// and that no terminal or toolkit reads as an instruction.
bool isPlainText(const QString &text, int maxChars) {
    if (text.isEmpty() || text.size() > maxChars)
        return false;
    for (const QChar character : text) {
        if (character.category() == QChar::Other_Control || character.category() == QChar::Other_Format)
            return false;
    }
    return true;
}

// Reads the keys of window.json one by one and remembers the first problem.
class WindowReader {
public:
    explicit WindowReader(const QJsonObject &object) : m_object(object) {}

    const std::optional<Error> &error() const { return m_error; }

    // "auto" leaves `target` alone, a number in the range sets it.
    void readAutoNumber(const QString &key, int minimum, int maximum, int &target) {
        const QJsonValue value = m_object.value(key);
        if (value.isUndefined() || value.toString() == automatic)
            return;
        const std::optional<int> number = wholeNumber(value, minimum, maximum);
        if (!number)
            return fail(key, QString("\"auto\" or a whole number from %1 to %2").arg(minimum).arg(maximum));
        target = *number;
    }

    void readNumber(const QString &key, int minimum, int maximum, int &target) {
        const QJsonValue value = m_object.value(key);
        if (value.isUndefined())
            return;
        const std::optional<int> number = wholeNumber(value, minimum, maximum);
        if (!number)
            return fail(key, QString("a whole number from %1 to %2").arg(minimum).arg(maximum));
        target = *number;
    }

    void readFont(const QString &key, QString &target) {
        const QJsonValue value = m_object.value(key);
        if (value.isUndefined() || value.toString() == automatic)
            return;
        if (!value.isString() || !isPlainText(value.toString(), maxFontNameChars))
            return fail(key, "\"auto\" or the name of a font");
        target = value.toString();
    }

    void readFormat(const QString &key, QString &target) {
        const QJsonValue value = m_object.value(key);
        if (value.isUndefined())
            return;
        if (!value.isString() || !isPlainText(value.toString(), maxFormatChars))
            return fail(key, "a date format such as \"HH:mm\" or \"d MMM\"");
        target = value.toString();
    }

    void readColor(const QString &role, QMap<QString, QString> &target) {
        const QString key = colorKey(role);
        const QJsonValue value = m_object.value(key);
        if (value.isUndefined() || value.toString() == automatic)
            return;
        if (!value.isString() || !WindowConfig::isColorValue(value.toString()))
            return fail(key, "\"auto\", a color such as \"#7aa2f7\", or the name of a theme color such as \"accent\"");
        target.insert(role, value.toString());
    }

    // A list of key sequences; one sequence may be written without the list.
    void readKeys(const QString &command, QMap<QString, QStringList> &target) {
        const QString key = commandKey(command);
        const QJsonValue value = m_object.value(key);
        if (value.isUndefined())
            return;
        const QString rule = "a list of keys such as [\"J\", \"Down\"]";
        const QJsonArray elements = value.isString() ? QJsonArray{value} : value.toArray();
        if ((!value.isString() && !value.isArray()) || elements.size() > maxKeysPerCommand)
            return fail(key, rule);
        QStringList sequences;
        for (const QJsonValue element : elements) {
            if (!element.isString() || !isPlainText(element.toString(), maxKeyChars))
                return fail(key, rule);
            sequences << element.toString();
        }
        target.insert(command, sequences);
    }

private:
    // JSON has one number type, so 12.0 counts and 12.5 does not.
    static std::optional<int> wholeNumber(const QJsonValue &value, int minimum, int maximum) {
        if (!value.isDouble())
            return std::nullopt;
        const double number = value.toDouble();
        if (!(number >= minimum && number <= maximum) || std::floor(number) != number)
            return std::nullopt;
        return static_cast<int>(number);
    }

    void fail(const QString &key, const QString &rule) {
        if (!m_error)
            m_error = Error{ErrorCode::Usage, QString("window.json: %1 must be %2.").arg(key, rule), {}};
    }

    const QJsonObject &m_object;
    std::optional<Error> m_error;
};

QJsonValue autoOr(int value, int automaticValue) {
    return value == automaticValue ? QJsonValue(automatic) : QJsonValue(value);
}

} // namespace

const QList<WindowCommand> &WindowConfig::commands() {
    static const QList<WindowCommand> list{
        {"next", {"J", "Down"}, "Next operation"},
        {"previous", {"K", "Up"}, "Previous operation"},
        {"first", {"G", "Home"}, "Newest operation"},
        {"last", {"Shift+G", "End"}, "Oldest operation"},
        {"switch_pane", {"Tab"}, "Move between source and result"},
        {"scroll_down", {"PgDown", "Ctrl+D"}, "Scroll the text down"},
        {"scroll_up", {"PgUp", "Ctrl+U"}, "Scroll the text up"},
        {"copy_result", {"C"}, "Copy the result"},
        {"copy_source", {"S"}, "Copy the source"},
        {"retry", {"R"}, "Run it again; the result goes to the clipboard"},
        {"delete", {"D", "Delete"}, "Delete the operation"},
        {"cancel_run", {"X"}, "Stop the action that is running"},
        {"set_key", {"A"}, "Enter the Gemini API key"},
        {"check_key", {"T"}, "Test the Gemini API key"},
        {"open_actions", {"O"}, "Open the actions folder"},
        {"open_config", {"E"}, "Open the settings folder"},
        {"reload", {"F5"}, "Read history and settings again"},
        {"help", {"?", "F1"}, "Show or hide the keys"},
        {"quit", {"Q"}, "Close the window"},
    };
    return list;
}

const QStringList &WindowConfig::colorRoles() {
    static const QStringList roles{
        "background", "foreground", "bright", "dim", "accent", "border",
        "selection", "selection_text", "ok", "warning", "error",
    };
    return roles;
}

bool WindowConfig::isColorValue(const QString &value) {
    if (value.isEmpty() || value.size() > 40)
        return false;
    if (value.startsWith('#')) {
        if (value.size() != 4 && value.size() != 7)
            return false;
        for (qsizetype index = 1; index < value.size(); ++index) {
            const char16_t unit = value.at(index).unicode();
            const bool hex = (unit >= u'0' && unit <= u'9') || (unit >= u'a' && unit <= u'f') || (unit >= u'A' && unit <= u'F');
            if (!hex)
                return false;
        }
        return true;
    }
    // The name of a color in colors.toml: lower-case letters, digits and
    // underscores, starting with a letter.
    for (qsizetype index = 0; index < value.size(); ++index) {
        const char16_t unit = value.at(index).unicode();
        const bool letter = unit >= u'a' && unit <= u'z';
        const bool other = (unit >= u'0' && unit <= u'9') || unit == u'_';
        if (!letter && !(other && index > 0))
            return false;
    }
    return true;
}

QStringList WindowConfig::keysFor(const QString &command) const {
    const auto found = keys.constFind(command);
    if (found != keys.constEnd())
        return found.value();
    for (const WindowCommand &known : commands()) {
        if (known.name == command)
            return known.defaultKeys;
    }
    return {};
}

Result<WindowConfig> WindowConfig::load(const QString &path, QStringList *unknownKeys) {
    const Result<QJsonObject> read = readSettingsFile(path, "window.json");
    if (!read.ok())
        return read.error();
    const QJsonObject object = read.value();

    if (unknownKeys) {
        QStringList known = plainKeys();
        for (const QString &role : colorRoles())
            known << colorKey(role);
        for (const WindowCommand &command : commands())
            known << commandKey(command.name);
        for (const QString &key : object.keys())
            if (!known.contains(key))
                *unknownKeys << key;
    }

    WindowConfig config;
    WindowReader reader(object);
    reader.readFont("font_family", config.fontFamily);
    reader.readAutoNumber("font_size", 6, 72, config.fontSize);
    reader.readAutoNumber("radius", 0, 40, config.radius);
    reader.readNumber("border_width", 0, 6, config.borderWidth);
    reader.readNumber("list_width", 24, 160, config.listWidth);
    reader.readNumber("history_limit", 10, 100000, config.historyLimit);
    reader.readFormat("time_format", config.timeFormat);
    reader.readFormat("date_format", config.dateFormat);
    reader.readFormat("detail_format", config.detailFormat);
    for (const QString &role : colorRoles())
        reader.readColor(role, config.colors);
    for (const WindowCommand &command : commands())
        reader.readKeys(command.name, config.keys);
    if (reader.error())
        return *reader.error();
    return config;
}

QList<SettingInfo> WindowConfig::describe() const {
    const WindowConfig defaults;
    QList<SettingInfo> settings{
        {"font_family",
         "The font: \"auto\" is the system's monospace font, the one the terminal uses; otherwise a font's name.",
         fontFamily.isEmpty() ? QJsonValue(automatic) : QJsonValue(fontFamily), automatic},
        {"font_size", "The text size in pixels (6 to 72): \"auto\" is the text size of the Omarchy shell.",
         autoOr(fontSize, 0), automatic},
        {"radius", "How round the corners of the panes are, in pixels (0 to 40): \"auto\" follows Hyprland's windows.",
         autoOr(radius, -1), automatic},
        {"border_width", "The width of the frames in pixels (0 to 6).", borderWidth, defaults.borderWidth},
        {"list_width", "The width of the list of operations in characters (24 to 160).", listWidth,
         defaults.listWidth},
        {"history_limit", "How many of the newest operations the list holds (10 to 100000).", historyLimit,
         defaults.historyLimit},
        {"time_format", "How the time of today's operations is written, as a Qt date format.", timeFormat,
         defaults.timeFormat},
        {"date_format", "How the day of older operations is written.", dateFormat, defaults.dateFormat},
        {"detail_format", "How the time of the selected operation is written in full.", detailFormat,
         defaults.detailFormat},
    };
    for (const QString &role : colorRoles()) {
        QString description = roleDescription(role);
        if (role == colorRoles().first())
            description = "Colors: \"auto\" follows the Omarchy theme; otherwise \"#rrggbb\", or the name of a color "
                          "in the theme's colors.toml such as \"accent\". "
                          + description;
        settings << SettingInfo{colorKey(role), description, colors.value(role, automatic), automatic};
    }
    for (const WindowCommand &command : commands()) {
        QString description = command.description + '.';
        if (command.name == commands().first().name)
            description = "Keys: each command takes a list of key sequences as Qt writes them (\"J\", \"Ctrl+D\", "
                          "\"Shift+G\", \"F5\"); an empty list leaves the command without a key. "
                          + description;
        settings << SettingInfo{commandKey(command.name), description,
                                QJsonArray::fromStringList(keysFor(command.name)),
                                QJsonArray::fromStringList(command.defaultKeys)};
    }
    return settings;
}

} // namespace fixer
