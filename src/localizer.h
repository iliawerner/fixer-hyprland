#pragma once

#include <QHash>
#include <QJsonValue>
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>

namespace fixer {

// The words of the notifications, in the user's language. Command output
// stays English, as in every Omarchy app, so scripts and agents can read it;
// only what a person sees pop up is translated.
//
// Catalogs are the Omarchy app format: flat JSON objects from the English text
// to its translation, one file per language code, compiled into the binary as
// :/i18n/<code>.json. They are read English first, then the base language,
// then the regional one ("pt", then "pt-BR"), so a missing string falls back
// one step at a time and finally to the English text itself.
//
// The user's own catalogs, ~/.config/fixer/i18n/<code>.json, are read after
// the built-in ones in the same order and win over them. That is how a
// language Fixer does not ship is added, and how any wording is changed: an
// en.json there maps an English text to the words the user prefers. The
// window's Translator reads the same files through readCatalogs(), and
// `fixer doctor` and the window report the ones that cannot be used
// (userCatalogProblems()).
class Localizer {
public:
    // The language of this session, see detectLanguage(), with the user's own
    // catalogs.
    Localizer();
    // A given language. Without `userDirectory` only the built-in catalogs
    // are read: that is what command output and the tests use.
    explicit Localizer(const QString &language, const QString &catalogDirectory = ":/i18n",
                       const QString &userDirectory = {});

    QString language() const { return m_language; }

    // The translation of `english`, or `english` when there is none.
    QString t(const QString &english) const;

    // The language to use: the code on the first line of
    // ~/.config/omarchy/language when that file holds a valid one (Omarchy's
    // Setup > Region > Language), else the language of LC_ALL, LC_MESSAGES or
    // LANG ("ru_RU.UTF-8" gives "ru"), else "en". Always in the one spelling
    // of canonicalLanguage(). `languageFile` overrides the path for tests.
    static QString detectLanguage(const QString &languageFile = {},
                                  const QProcessEnvironment &environment = QProcessEnvironment::systemEnvironment());
    // The file detectLanguage() reads first: ~/.config/omarchy/language.
    static QString languageFilePath(const QProcessEnvironment &environment = QProcessEnvironment::systemEnvironment());

private:
    QString m_language;
    QHash<QString, QString> m_strings;
};

// A language code in the one spelling Omarchy uses and catalogs are named by:
// the language in small letters, then, when there is one, a dash and the
// region in capitals ("ru", "fil", "pt-BR"). A code written by hand as
// "pt-br", "PT-BR" or "pt_BR" gives "pt-BR", so the catalogs, the plural
// forms and the formats of dates and numbers all know the same language.
// Empty when `code` is not a language code at all.
QString canonicalLanguage(const QString &code);

// The catalogs for `language` from each folder in turn, merged into one
// table: within a folder English first, then the base language, then the
// regional one, and a later folder over an earlier one. A value is a string,
// or an object of plural forms keyed by CLDR category for a counted string
// ({"one": "%n action", "other": "%n actions"}); an empty string is no
// translation. A catalog is read like a settings file (jsonc.h): comments
// and trailing commas are fine. A missing or broken file, one larger than a
// megabyte, or one that is not an ordinary file adds nothing.
QHash<QString, QJsonValue> readCatalogs(const QString &language, const QStringList &directories);

// What is wrong with the user's own catalogs in `directory`, one English
// sentence per file that would be ignored: not valid JSON (with the line),
// not an object, too large, not an ordinary file, or not named after a
// language. A broken catalog never stops anything, so without this nobody
// would learn why their wording does not show. Empty when all is well or
// there is no such folder.
QStringList userCatalogProblems(const QString &directory);

} // namespace fixer
