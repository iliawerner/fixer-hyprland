#include "textutil.h"

#include <QChar>
#include <QRandomGenerator>
#include <QUuid>

namespace fixer {

namespace {

constexpr int maxSlugLength = 60;
constexpr int maxActionNameLength = 80;
constexpr int maxModelIdLength = 200;
constexpr int sentinelHexDigits = 32;
const QByteArray sentinelPrefix = "fixer-sentinel-";

// The code point that starts at `index`, and how many UTF-16 units it takes.
// A surrogate without its partner is returned as it is, one unit long.
struct CodePoint {
    char32_t value = 0;
    int units = 1;
};

CodePoint codePointAt(const QString &text, qsizetype index) {
    const QChar first = text.at(index);
    if (first.isHighSurrogate() && index + 1 < text.size() && text.at(index + 1).isLowSurrogate())
        return CodePoint{QChar::surrogateToUcs4(first, text.at(index + 1)), 2};
    return CodePoint{first.unicode(), 1};
}

bool isAsciiLetter(char32_t c) {
    return (c >= U'a' && c <= U'z') || (c >= U'A' && c <= U'Z');
}

bool isAsciiDigit(char32_t c) {
    return c >= U'0' && c <= U'9';
}

// The Latin spelling of a lower-case Russian or Ukrainian letter, or nullptr
// for any other character. The hard and the soft sign have no sound of their
// own and give an empty string.
const char *transliterated(char32_t lower) {
    switch (lower) {
    case U'а': return "a";
    case U'б': return "b";
    case U'в': return "v";
    case U'г': return "g";
    case U'ґ': return "g";
    case U'д': return "d";
    case U'е': return "e";
    case U'ё': return "yo";
    case U'є': return "ye";
    case U'ж': return "zh";
    case U'з': return "z";
    case U'и': return "i";
    case U'і': return "i";
    case U'ї': return "yi";
    case U'й': return "y";
    case U'к': return "k";
    case U'л': return "l";
    case U'м': return "m";
    case U'н': return "n";
    case U'о': return "o";
    case U'п': return "p";
    case U'р': return "r";
    case U'с': return "s";
    case U'т': return "t";
    case U'у': return "u";
    case U'ф': return "f";
    case U'х': return "kh";
    case U'ц': return "ts";
    case U'ч': return "ch";
    case U'ш': return "sh";
    case U'щ': return "shch";
    case U'ъ': return "";
    case U'ы': return "y";
    case U'ь': return "";
    case U'э': return "e";
    case U'ю': return "yu";
    case U'я': return "ya";
    default: return nullptr;
    }
}

// What one character of a name contributes to its slug.
struct SlugPiece {
    enum class Kind { Text, Dropped, Separator };
    Kind kind = Kind::Separator;
    QString text;
};

SlugPiece slugPiece(char32_t codePoint) {
    const char32_t lower = QChar::toLower(codePoint);
    if (isAsciiLetter(lower) || isAsciiDigit(lower))
        return SlugPiece{SlugPiece::Kind::Text, QString(QChar(static_cast<char16_t>(lower)))};
    if (const char *latin = transliterated(lower)) {
        const QString text = QString::fromLatin1(latin);
        return SlugPiece{text.isEmpty() ? SlugPiece::Kind::Dropped : SlugPiece::Kind::Text, text};
    }
    // A letter of another script, or an accent that belongs to one, leaves
    // no trace: a dash in its place would cut a word in two.
    if (QChar::isLetter(codePoint) || QChar::isMark(codePoint))
        return SlugPiece{SlugPiece::Kind::Dropped, {}};
    return SlugPiece{SlugPiece::Kind::Separator, {}};
}

bool isLowerHexDigit(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
}

} // namespace

int codePointCount(const QString &text) {
    int count = 0;
    for (qsizetype index = 0; index < text.size(); index += codePointAt(text, index).units)
        ++count;
    return count;
}

QString slugify(const QString &name) {
    // Composed form first, so "й" typed as "и" plus a combining breve is still
    // the one letter the table knows.
    const QString composed = name.normalized(QString::NormalizationForm_C);
    QString slug;
    bool dashPending = false;
    for (qsizetype index = 0; index < composed.size();) {
        const CodePoint codePoint = codePointAt(composed, index);
        index += codePoint.units;
        const SlugPiece piece = slugPiece(codePoint.value);
        if (piece.kind == SlugPiece::Kind::Separator) {
            dashPending = true;
        } else if (piece.kind == SlugPiece::Kind::Text) {
            // The dash is written only between two pieces of text, which
            // keeps dashes single and away from both ends.
            if (dashPending && !slug.isEmpty())
                slug += '-';
            dashPending = false;
            slug += piece.text;
        }
    }
    slug.truncate(maxSlugLength);
    while (slug.endsWith('-'))
        slug.chop(1);
    return slug;
}

// The two checks below walk the characters instead of using a regular
// expression: "$" in a pattern also matches before a final line break, and
// these names go into file paths and URLs.

bool isValidActionName(const QString &name) {
    if (name.isEmpty() || name.size() > maxActionNameLength || name.at(0) == '-')
        return false;
    for (const QChar c : name) {
        const char32_t unit = c.unicode();
        if (!isAsciiLetter(unit) && !isAsciiDigit(unit) && unit != U'-')
            return false;
    }
    return true;
}

bool isValidModelId(const QString &model) {
    if (model.isEmpty() || model.size() > maxModelIdLength)
        return false;
    for (const QChar c : model) {
        const char32_t unit = c.unicode();
        const bool punctuation = unit == U'/' || unit == U'.' || unit == U'_' || unit == U'-';
        if (!isAsciiLetter(unit) && !isAsciiDigit(unit) && !punctuation)
            return false;
    }
    // The id becomes part of the request path. The host cannot change and the
    // key stays in a header, but an id must not walk to another path either.
    if (model.contains("..") || model.contains("//") || model.startsWith('/') || model.endsWith('/'))
        return false;
    return true;
}

QString singleLine(const QString &text, int maxChars) {
    if (maxChars <= 0)
        return {};
    QString line;
    line.reserve(text.size());
    int length = 0;                   // code points in `line`
    qsizetype cutAt = 0;              // where `line` holds maxChars - 1 code points
    bool spacePending = false;
    const auto countOne = [&] {
        ++length;
        if (length == maxChars - 1)
            cutAt = line.size();
    };
    for (qsizetype index = 0; index < text.size();) {
        const CodePoint codePoint = codePointAt(text, index);
        const qsizetype start = index;
        index += codePoint.units;
        // Line breaks and tabs are control characters too, so whitespace is
        // recognised first: they become a space instead of vanishing.
        if (QChar::isSpace(codePoint.value)) {
            spacePending = true;
            continue;
        }
        const QChar::Category category = QChar::category(codePoint.value);
        if (category == QChar::Other_Control || category == QChar::Other_Format
            || category == QChar::Other_Surrogate)
            continue;
        if (spacePending && !line.isEmpty()) {
            line += ' ';
            countOne();
        }
        spacePending = false;
        line.append(text.constData() + start, codePoint.units);
        countOne();
    }
    if (length <= maxChars)
        return line;
    line.truncate(cutAt);
    return line + QChar(0x2026);
}

QString withoutTerminalControls(const QString &text) {
    QString safe = text;
    for (QChar &character : safe) {
        const char16_t code = character.unicode();
        // C0 without line break and tab, DEL, and C1, which some terminals
        // read as the start of a sequence just like ESC.
        const bool control = (code < 0x20 && code != u'\n' && code != u'\t') || (code >= 0x7f && code <= 0x9f);
        if (control)
            character = QChar(0xFFFD);
    }
    return safe;
}

QString newUuid() {
    return QUuid::createUuid().toString(QUuid::WithoutBraces).toLower();
}

QByteArray makeSentinel() {
    // The system generator, not the seeded global one: the marker must not be
    // guessable or repeat between two runs started in the same millisecond.
    quint32 words[sentinelHexDigits / 8];
    QRandomGenerator::system()->fillRange(words);
    QByteArray sentinel = sentinelPrefix;
    for (const quint32 word : words)
        sentinel += QByteArray::number(word, 16).rightJustified(8, '0');
    return sentinel;
}

bool isSentinel(const QByteArray &clipboardText) {
    if (clipboardText.size() != sentinelPrefix.size() + sentinelHexDigits || !clipboardText.startsWith(sentinelPrefix))
        return false;
    for (qsizetype index = sentinelPrefix.size(); index < clipboardText.size(); ++index)
        if (!isLowerHexDigit(clipboardText.at(index)))
            return false;
    return true;
}

} // namespace fixer
