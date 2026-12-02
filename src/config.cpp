#include "config.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>

#include <algorithm>
#include <cmath>
#include <optional>

#include "textutil.h"

namespace fixer {

namespace {

const QStringList &knownKeys() {
    static const QStringList keys{
        "default_model", "retention_days", "verify_selection", "paste_in_terminals",
        "terminal_classes", "strict_selection", "keep_result_in_clipboard", "paste_settle_ms",
        "max_input_chars", "capture_timeout_ms", "copy_key", "paste_key",
    };
    return keys;
}

// How long nothing may have changed around a config.json that is missing
// before it is believed to be missing for good. A save or a stow is over in
// milliseconds; ten seconds cost nothing, as history is cleaned up by days.
constexpr qint64 settledMs = 10000;

// How many letters have to be added, dropped or replaced to get from one
// word to the other.
int editDistance(const QString &from, const QString &to) {
    QList<int> previous(to.size() + 1);
    for (qsizetype column = 0; column <= to.size(); ++column)
        previous[column] = int(column);
    for (qsizetype row = 1; row <= from.size(); ++row) {
        QList<int> current(to.size() + 1);
        current[0] = int(row);
        for (qsizetype column = 1; column <= to.size(); ++column) {
            const int replaced = previous[column - 1] + (from.at(row - 1) == to.at(column - 1) ? 0 : 1);
            current[column] = std::min({replaced, previous[column] + 1, current[column - 1] + 1});
        }
        previous = current;
    }
    return previous[to.size()];
}

// Whether a key Fixer does not know reads like retention_days: the same
// letters with other capitals or punctuation ("retentionDays"), a slip of
// the finger away ("retension_days", "retention_day"), or made of the words
// someone would reach for ("history_days", "retain"). Nothing else in
// config.json is counted in days, so a key about days is about this.
bool looksLikeRetention(const QString &key) {
    QString letters;
    for (const QChar character : key)
        if (character.isLetterOrNumber())
            letters += character.toLower();
    // Far longer than the name itself is not a slip of the finger.
    if (letters.isEmpty() || letters.size() > 64)
        return false;
    for (const char *word : {"retention", "retain", "days"})
        if (letters.contains(QLatin1String(word)))
            return true;
    return editDistance(letters, "retentiondays") <= 2;
}

// The nearest folder above `path` that is there.
QString nearestFolder(const QString &path) {
    QString current = QFileInfo(QDir::cleanPath(path)).absolutePath();
    while (!QFileInfo(current).isDir()) {
        const QString parent = QFileInfo(current).absolutePath();
        if (parent == current || parent.isEmpty())
            break;
        current = parent;
    }
    return current;
}

// "auto", or "code:" and one to four digits. Checked by hand because "$" in a
// regular expression would also accept a trailing line break, and the value
// ends up inside an expression sent to Hyprland.
bool isKeySetting(const QString &value) {
    if (value == "auto")
        return true;
    const QString prefix = "code:";
    if (!value.startsWith(prefix))
        return false;
    const qsizetype digits = value.size() - prefix.size();
    if (digits < 1 || digits > 4)
        return false;
    for (qsizetype index = prefix.size(); index < value.size(); ++index) {
        const char16_t unit = value.at(index).unicode();
        if (unit < u'0' || unit > u'9')
            return false;
    }
    return true;
}

// Reads the keys of config.json one by one and remembers the first problem,
// so load() is a plain list of keys without a check after every line.
class SettingsReader {
public:
    explicit SettingsReader(const QJsonObject &object) : m_object(object) {}

    const std::optional<Error> &error() const { return m_error; }

    void readBool(const QString &key, bool &target) {
        const QJsonValue value = m_object.value(key);
        if (value.isUndefined())
            return;
        if (!value.isBool())
            return fail(key, "true or false");
        target = value.toBool();
    }

    void readNumber(const QString &key, int minimum, int maximum, int &target) {
        const std::optional<int> number = wholeNumber(key, minimum, maximum);
        if (number)
            target = *number;
        else if (m_object.contains(key))
            fail(key, QString("a whole number from %1 to %2").arg(minimum).arg(maximum));
    }

    void readRetentionDays(int &target) {
        const QString key = "retention_days";
        const std::optional<int> days = wholeNumber(key, 0, 90);
        if (days && (*days == 0 || *days == 7 || *days == 30 || *days == 90))
            target = *days;
        else if (m_object.contains(key))
            fail(key, "0, 7, 30 or 90");
    }

    void readModel(QString &target) {
        const QString key = "default_model";
        const QJsonValue value = m_object.value(key);
        if (value.isUndefined())
            return;
        if (!value.isString() || !isValidModelId(value.toString()))
            return fail(key, "a model id such as models/gemini-3.6-flash");
        target = value.toString();
    }

    void readKey(const QString &key, QString &target) {
        const QJsonValue value = m_object.value(key);
        if (value.isUndefined())
            return;
        if (!value.isString() || !isKeySetting(value.toString()))
            return fail(key, "\"auto\" or a key code such as \"code:54\"");
        target = value.toString();
    }

    void readStrings(const QString &key, QStringList &target) {
        const QJsonValue value = m_object.value(key);
        if (value.isUndefined())
            return;
        if (!value.isArray())
            return fail(key, "a list of strings");
        QStringList strings;
        for (const QJsonValue element : value.toArray()) {
            if (!element.isString())
                return fail(key, "a list of strings");
            strings << element.toString();
        }
        target = strings;
    }

private:
    // The value of `key` when it is a JSON number without a fraction inside
    // the range. JSON has one number type, so 500.0 counts and 1.5 does not.
    std::optional<int> wholeNumber(const QString &key, int minimum, int maximum) const {
        const QJsonValue value = m_object.value(key);
        if (!value.isDouble())
            return std::nullopt;
        const double number = value.toDouble();
        if (!(number >= minimum && number <= maximum) || std::floor(number) != number)
            return std::nullopt;
        return static_cast<int>(number);
    }

    void fail(const QString &key, const QString &rule) {
        if (!m_error)
            m_error = Error{ErrorCode::Usage, QString("config.json: %1 must be %2.").arg(key, rule), {}};
    }

    const QJsonObject &m_object;
    std::optional<Error> m_error;
};

} // namespace

QStringList Config::defaultTerminalClasses() {
    return {
        "Alacritty",
        "kitty",
        "foot",
        "footclient",
        "org.codeberg.dnkl.foot",
        "com.mitchellh.ghostty",
        "ghostty",
        "org.wezfurlong.wezterm",
        "wezterm",
        "org.kde.konsole",
        "konsole",
        "org.kde.yakuake",
        "org.gnome.Terminal",
        "gnome-terminal-server",
        "org.gnome.Console",
        "kgx",
        "org.gnome.Ptyxis",
        "xterm",
        "XTerm",
        "URxvt",
        "st",
        "st-256color",
        "tilix",
        "com.gexperts.Tilix",
        "terminator",
        "xfce4-terminal",
        "com.raggesilver.BlackBox",
        "rio",
        "contour",
        "cool-retro-term",
        "com.system76.CosmicTerm",
        "io.elementary.terminal",
        "dev.warp.Warp",
        "lxterminal",
        "qterminal",
        "sakura",
        "mate-terminal",
        "terminology",
        "termite",
    };
}

Result<Config> Config::load(const QString &path, QStringList *unknownKeys) {
    bool missing = false;
    const Result<QJsonObject> read = readSettingsFile(path, "config.json", &missing);
    if (!read.ok())
        return read.error();
    const QJsonObject object = read.value();

    Config config;
    config.fileMissing = missing;
    // Collected before the values are checked, so `fixer doctor` can report a
    // misspelt key and a bad value of another key in one go.
    for (const QString &key : object.keys()) {
        if (knownKeys().contains(key))
            continue;
        if (unknownKeys)
            *unknownKeys << key;
        if (config.retentionLookalike.isEmpty() && looksLikeRetention(key))
            config.retentionLookalike = key;
    }

    SettingsReader reader(object);
    reader.readModel(config.defaultModel);
    reader.readRetentionDays(config.retentionDays);
    reader.readBool("verify_selection", config.verifySelection);
    reader.readBool("paste_in_terminals", config.pasteInTerminals);
    reader.readStrings("terminal_classes", config.terminalClasses);
    reader.readBool("strict_selection", config.strictSelection);
    reader.readBool("keep_result_in_clipboard", config.keepResultInClipboard);
    reader.readNumber("paste_settle_ms", 0, 5000, config.pasteSettleMs);
    reader.readNumber("max_input_chars", 1, 1000000, config.maxInputChars);
    reader.readNumber("capture_timeout_ms", 50, 5000, config.captureTimeoutMs);
    reader.readKey("copy_key", config.copyKey);
    reader.readKey("paste_key", config.pasteKey);
    if (reader.error())
        return *reader.error();
    return config;
}

QString Config::retentionWarning() const {
    if (retentionLookalike.isEmpty())
        return {};
    return QString("config.json: %1 looks like retention_days misspelt. Nothing is deleted from history until it "
                   "is corrected or removed.")
        .arg(singleLine(retentionLookalike, 60));
}

bool retentionIsKnown(const Config &config, const QString &configFile, const QDateTime &now) {
    if (!config.retentionLookalike.isEmpty())
        return false;
    if (!config.fileMissing) {
        // The file may have been saved again since it was read: a run waits
        // for the model for many seconds. What it says now has to be what
        // was read, or the entries its owner has just chosen to keep would go.
        if (!isThere(configFile))
            return true;
        const Result<Config> current = Config::load(configFile);
        return current.ok() && current.value().retentionLookalike.isEmpty()
            && current.value().retentionDays == config.retentionDays;
    }
    // It was missing when it was read. There now: it was being saved.
    if (isThere(configFile))
        return false;
    const QDateTime changed = QFileInfo(nearestFolder(configFile)).lastModified();
    return changed.isValid() && changed.msecsTo(now) >= settledMs;
}

QList<SettingInfo> Config::describe() const {
    const Config defaults;
    const auto list = [](const QStringList &strings) { return QJsonValue(QJsonArray::fromStringList(strings)); };
    return {
        {"default_model", "The Gemini model for actions that do not name one.", defaultModel, defaults.defaultModel},
        {"retention_days", "How many days history is kept: 7, 30 or 90. 0 keeps it forever.", retentionDays,
         defaults.retentionDays},
        {"verify_selection",
         "Copy the selection again before pasting, and paste only when it is still the same text.", verifySelection,
         defaults.verifySelection},
        {"paste_in_terminals",
         "Paste into terminals too. Off by default: a terminal runs what is pasted into it.", pasteInTerminals,
         defaults.pasteInTerminals},
        {"terminal_classes",
         "Window classes treated as terminals where a window has no terminal tag. Setting this replaces the whole "
         "list.",
         list(terminalClasses), list(defaults.terminalClasses)},
        {"strict_selection", "Run only when the copied text equals the primary selection.", strictSelection,
         defaults.strictSelection},
        {"keep_result_in_clipboard",
         "Leave the result on the clipboard after a paste instead of putting back what was there before.",
         keepResultInClipboard, defaults.keepResultInClipboard},
        {"paste_settle_ms",
         "How long to wait after a paste before the clipboard is put back, in milliseconds (0 to 5000).",
         pasteSettleMs, defaults.pasteSettleMs},
        {"max_input_chars", "The longest selection that is sent, in characters (1 to 1000000).", maxInputChars,
         defaults.maxInputChars},
        {"capture_timeout_ms", "How long a window may take to answer Copy, in milliseconds (50 to 5000).",
         captureTimeoutMs, defaults.captureTimeoutMs},
        {"copy_key",
         "The key sent for Copy: \"auto\" finds the key that carries C; otherwise a key code such as \"code:54\".",
         copyKey, defaults.copyKey},
        {"paste_key",
         "The key sent for Paste: \"auto\" finds the key that carries V; otherwise a key code such as \"code:55\".",
         pasteKey, defaults.pasteKey},
    };
}

} // namespace fixer
