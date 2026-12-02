#include "jsonc.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QStringList>

#include <cerrno>
#include <cstring>

#include <sys/stat.h>

#include "textutil.h"

namespace fixer {

namespace {

constexpr int maxDetailChars = 200;
constexpr int templateLineWidth = 78;

bool isBlank(char character) {
    return character == ' ' || character == '\t' || character == '\n' || character == '\r';
}

// The 1-based line of a byte position.
int lineOf(const QByteArray &text, qsizetype offset) {
    return int(text.left(qMax<qsizetype>(offset, 0)).count('\n')) + 1;
}

// A comment block: the text wrapped to the line width, every line behind
// `prefix` and two slashes.
QStringList commentLines(const QString &text, const QString &prefix) {
    QStringList lines;
    QString line;
    for (const QString &word : text.split(' ', Qt::SkipEmptyParts)) {
        if (!line.isEmpty() && prefix.size() + 3 + line.size() + 1 + word.size() > templateLineWidth) {
            lines << prefix + "// " + line;
            line.clear();
        }
        line += (line.isEmpty() ? QString() : QString(" ")) + word;
    }
    if (!line.isEmpty())
        lines << prefix + "// " + line;
    return lines;
}

} // namespace

QByteArray withoutJsonComments(const QByteArray &text) {
    QByteArray result = text;
    enum class State { Code, String, Escape, LineComment, BlockComment };
    State state = State::Code;
    // A comma with nothing but blanks and comments after it so far. When the
    // next thing is the end of its object or list, it was a trailing one.
    qsizetype pendingComma = -1;
    for (qsizetype index = 0; index < result.size(); ++index) {
        const char character = result.at(index);
        const char next = index + 1 < result.size() ? result.at(index + 1) : '\0';
        switch (state) {
        case State::Code:
            if (character == '/' && (next == '/' || next == '*')) {
                state = next == '/' ? State::LineComment : State::BlockComment;
                result[index] = ' ';
                result[index + 1] = ' ';
                ++index;
            } else if (character == ',') {
                pendingComma = index;
            } else if (character == '}' || character == ']') {
                if (pendingComma >= 0)
                    result[pendingComma] = ' ';
                pendingComma = -1;
            } else if (!isBlank(character)) {
                pendingComma = -1;
                if (character == '"')
                    state = State::String;
            }
            break;
        case State::String:
            if (character == '\\')
                state = State::Escape;
            else if (character == '"')
                state = State::Code;
            break;
        case State::Escape:
            state = State::String;
            break;
        case State::LineComment:
            if (character == '\n')
                state = State::Code;
            else
                result[index] = ' ';
            break;
        case State::BlockComment:
            if (character == '*' && next == '/') {
                result[index] = ' ';
                result[index + 1] = ' ';
                ++index;
                state = State::Code;
            } else if (character != '\n') {
                result[index] = ' ';
            }
            break;
        }
    }
    return result;
}

bool isThere(const QString &path) {
    const QFileInfo info(path);
    // exists() follows links and so says no for one that leads nowhere or
    // in a circle; such a link is still something its owner put there.
    return info.exists() || info.isSymLink();
}

QString lookProblem(const QString &path) {
    QString current = QDir::cleanPath(path);
    while (true) {
        const QByteArray native = QFile::encodeName(current);
        struct stat info {};
        if (::lstat(native.constData(), &info) == 0) {
            // Something is there. A link must lead somewhere, and what
            // stands above a missing file must be a folder.
            struct stat target {};
            if (::stat(native.constData(), &target) != 0)
                return QString("%1 is a link that leads nowhere").arg(current);
            if (current != QDir::cleanPath(path) && !S_ISDIR(target.st_mode))
                return QString("%1 is not a folder").arg(current);
            return {};
        }
        // Missing is fine; anything else (no permission to look, a link in a
        // circle higher up) means nobody knows what is there.
        if (errno != ENOENT && errno != ENOTDIR)
            return QString("%1 cannot be looked at (%2)").arg(current, QString::fromLocal8Bit(std::strerror(errno)));
        const QString parent = QFileInfo(current).absolutePath();
        if (parent == current || parent.isEmpty())
            return {};
        current = parent;
    }
}

std::optional<QByteArray> readSmallFile(const QString &path, qint64 maxBytes, QString *problem) {
    const auto fail = [problem](const QString &why) {
        if (problem)
            *problem = why;
        return std::nullopt;
    };
    const QFileInfo info(path);
    if (!info.exists() && info.isSymLink())
        return fail("is a link that leads nowhere");
    // isFile() follows links, so a link to a device is refused as well.
    if (!info.isFile())
        return fail("is not an ordinary file");
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return fail("could not be read");
    // One byte past the limit tells a file that is too large from one that
    // is exactly as large as allowed, whatever the file system says its size is.
    const QByteArray text = file.read(maxBytes + 1);
    if (text.size() > maxBytes)
        return fail(maxBytes == maxSettingsBytes ? QString("is larger than one megabyte")
                                                 : QString("is larger than %1 bytes").arg(maxBytes));
    return text;
}

Result<QJsonObject> parseSettingsText(const QByteArray &contents, const QString &name) {
    QByteArray text = contents;
    // An editor's byte order mark is not JSON. Blanked rather than removed, so
    // the positions below stay those of the file.
    if (text.startsWith("\xEF\xBB\xBF"))
        text.replace(0, 3, "   ");
    const QByteArray json = withoutJsonComments(text);

    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(json, &parseError);
    if (parseError.error != QJsonParseError::NoError) {
        // The parser's own words and the line, never a piece of the file.
        const QString where = QString("%1 at line %2").arg(parseError.errorString()).arg(lineOf(json, parseError.offset));
        return Error{ErrorCode::Usage, QString("%1 is not valid JSON: %2.").arg(name, singleLine(where, maxDetailChars)),
                     singleLine(where, maxDetailChars)};
    }
    if (!document.isObject())
        return Error{ErrorCode::Usage, QString("%1 must be a JSON object.").arg(name),
                     "The top-level value is not an object."};
    return document.object();
}

Result<QJsonObject> readSettingsFile(const QString &path, const QString &name, bool *missing) {
    if (missing)
        *missing = false;
    if (!isThere(path)) {
        // No such file. That means "the defaults" only when the folder it
        // would be in can be looked into.
        const QString inTheWay = lookProblem(path);
        if (!inTheWay.isEmpty())
            return Error{ErrorCode::Usage,
                         QString("%1 cannot be read: %2.").arg(name, singleLine(inTheWay, maxDetailChars)), {}};
        // Looked at again: a file that arrived while its folders were being
        // looked at (an editor that was saving it) is read, not taken for
        // missing.
        if (!isThere(path)) {
            if (missing)
                *missing = true;
            return QJsonObject{};
        }
    }
    QString problem;
    const std::optional<QByteArray> text = readSmallFile(path, maxSettingsBytes, &problem);
    if (!text)
        return Error{ErrorCode::Usage, QString("%1 %2.").arg(name, problem), {}};
    return parseSettingsText(*text, name);
}

QString settingText(const QJsonValue &value) {
    if (value.isArray()) {
        QStringList elements;
        for (const QJsonValue element : value.toArray())
            elements << settingText(element);
        return '[' + elements.join(", ") + ']';
    }
    // A value alone is not a JSON document for Qt before 6.9 in every case, so
    // it is written inside a list and the brackets are cut off again.
    const QByteArray wrapped = QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
    return QString::fromUtf8(wrapped.mid(1, wrapped.size() - 2));
}

QString settingsTemplate(const QStringList &intro, const QList<SettingInfo> &settings) {
    const QString indent = "    ";
    QStringList lines;
    for (const QString &line : intro)
        lines << (line.isEmpty() ? QString("//") : "// " + line);
    lines << "{";
    for (const SettingInfo &setting : settings) {
        lines << commentLines(setting.description, indent);
        // One line whatever its length: a setting spread over several
        // commented lines would break the file when only its first line is
        // uncommented.
        lines << QString("%1// %2: %3,").arg(indent, settingText(setting.key), settingText(setting.defaultValue));
        lines << QString();
    }
    if (!lines.isEmpty() && lines.last().isEmpty())
        lines.removeLast();
    lines << "}";
    return lines.join('\n') + '\n';
}

} // namespace fixer
