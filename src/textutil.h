#pragma once

#include <QByteArray>
#include <QString>

namespace fixer {

// Length as a person counts it closely enough: Unicode code points, so an
// emoji is one and not two.
int codePointCount(const QString &text);

// A name usable as an action file and as the argument of `fixer run`:
// lower-case Latin letters, digits and single dashes. Cyrillic is
// transliterated ("Исправить текст" gives "ispravit-tekst"), other letters
// are dropped. Empty when nothing usable is left.
QString slugify(const QString &name);

// Latin letters, digits and dashes, not starting with a dash: "fix-grammar".
bool isValidActionName(const QString &name);

// Latin letters, digits and / . - _ only, without "..", "//" or a slash at
// either end: "models/gemini-3.6-flash". Checked before the id becomes part of
// a URL path.
bool isValidModelId(const QString &model);

// One line for a notification or a list: control characters removed, runs of
// whitespace collapsed to a space, cut to `maxChars` code points with an
// ellipsis. Never used for the user's text in notifications; used for error
// details that came from a tool or a server.
QString singleLine(const QString &text, int maxChars);

// `text` with every control character except line break and tab replaced by
// U+FFFD. For printing text Fixer did not write (a model's answer) on a
// terminal, where an escape sequence could change what the terminal shows,
// its title or its clipboard.
QString withoutTerminalControls(const QString &text);

// A lower-case UUID without braces.
QString newUuid();

// The one-time marker of a confirmed copy: "fixer-sentinel-" and 32 random
// hex digits. isSentinel() recognises one left behind by a run that was killed.
QByteArray makeSentinel();
bool isSentinel(const QByteArray &clipboardText);

} // namespace fixer
