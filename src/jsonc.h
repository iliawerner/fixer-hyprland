#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QString>
#include <QStringList>

#include <optional>

#include "result.h"

namespace fixer {

// The settings files are JSON that a person edits by hand, so they may carry
// what hand-edited JSON usually carries (Waybar's configuration is the model):
// comments, `// to the end of the line` and `/* between these */`, and a comma
// after the last element of an object or a list.

// `text` with every comment and every such comma replaced by spaces. Line
// breaks stay where they were, so a position in the result is the same
// position in the file. Text inside a string is never touched.
QByteArray withoutJsonComments(const QByteArray &text);

// How large a settings file or a catalog may be. Fixer's own are a few
// kilobytes; the limit keeps a file that is not one of them out of memory.
inline constexpr qint64 maxSettingsBytes = 1024 * 1024;

// Whether there is anything at `path`: a file, or a link, also one that leads
// nowhere. A settings file kept as a link into a folder that is not mounted
// today is not "no settings file": its settings are unknown, and acting on
// the defaults instead could delete history its owner meant to keep.
bool isThere(const QString &path);

// Why nobody can tell whether `path` is there, or empty when that can be
// told. It cannot when something above it is in the way: a folder that is a
// link leading nowhere (GNU stow links whole folders, and ~/.config/fixer may
// be one into a place that is not mounted today), a folder that may not be
// looked into, a file where a folder should be. A file that is plainly
// missing in a folder that is plainly there, or below a folder that is
// plainly missing, is no problem: that is "no settings file". The sentence
// names the folder that is in the way and does not end with a period.
QString lookProblem(const QString &path);

// The whole of `path` when it is an ordinary file of at most `maxBytes`.
// Otherwise nothing, and `problem`, when given, ends a sentence that starts
// with the file's name: "is a link that leads nowhere", "is not an ordinary
// file", "is larger than one megabyte", "could not be read". A named pipe or
// a device is never opened: opening one can wait forever, and a hotkey's run
// must never wait for a file somebody left in the settings folder.
std::optional<QByteArray> readSmallFile(const QString &path, qint64 maxBytes = maxSettingsBytes,
                                        QString *problem = nullptr);

// Parses what a settings file or a catalog holds: one JSON object, with
// comments and trailing commas allowed and a byte order mark ignored. `name`
// is what the messages call the file ("config.json"). A Usage error
// otherwise: "<name> is not valid JSON: <the parser's words> at line <n>." or
// "<name> must be a JSON object." Neither ever quotes a piece of the file.
Result<QJsonObject> parseSettingsText(const QByteArray &text, const QString &name);

// Reads `path` as one JSON object. A file that is plainly missing is an empty
// object: every key then has its default; `missing`, when given, tells that
// case from a file that holds an empty object. Everything else is a Usage
// error whose message says what is wrong: a file whose folder cannot be
// looked into (lookProblem()), one that is there (isThere()) and cannot be
// read (readSmallFile()), one that does not parse (parseSettingsText()).
// Acting on the defaults in any of those cases could delete history its
// owner's settings say to keep.
Result<QJsonObject> readSettingsFile(const QString &path, const QString &name, bool *missing = nullptr);

// One setting, as `fixer config` lists it and as the commented file that
// `fixer config init` writes shows it.
struct SettingInfo {
    QString key;             // the JSON key: "retention_days"
    QString description;     // one or two English sentences
    QJsonValue value;        // what is in effect
    QJsonValue defaultValue;
};

// A value as it is written in a settings file, on one line: "auto", 30, true,
// ["J", "Down"].
QString settingText(const QJsonValue &value);

// A settings file in which every setting is there and commented out, with its
// description above it and its default as the value. Each setting is exactly
// one line, however long its value, so that removing the two slashes in
// front of that line changes exactly that setting and nothing else. `intro`
// is the comment at the top, one line per list element. Reading the text back
// gives the defaults, and so does reading it with every setting uncommented.
QString settingsTemplate(const QStringList &intro, const QList<SettingInfo> &settings);

} // namespace fixer
