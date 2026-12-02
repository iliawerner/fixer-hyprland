#include "localizer.h"

#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStringList>

#include "jsonc.h"
#include "paths.h"
#include "textutil.h"

namespace fixer {

namespace {

// Adds the strings of one catalog file, overriding what earlier catalogs
// said. A missing or broken file adds nothing: the previous step of the
// fallback, and finally the English text, still answers. A catalog is read
// like a settings file: an ordinary file of at most a megabyte, which may
// carry comments and trailing commas.
void mergeCatalog(QHash<QString, QJsonValue> &strings, const QString &path) {
    const std::optional<QByteArray> text = readSmallFile(path);
    if (!text)
        return;
    const Result<QJsonObject> parsed = parseSettingsText(*text, QString());
    if (!parsed.ok())
        return;
    const QJsonObject &catalog = parsed.value();
    for (auto entry = catalog.begin(); entry != catalog.end(); ++entry) {
        const bool text = entry.value().isString() && !entry.value().toString().isEmpty();
        if (text || entry.value().isObject())
            strings.insert(entry.key(), entry.value());
    }
}

// The catalogs to read, from the most general to the most specific: English,
// the base language, then the regional one. A code that is not a language
// code never becomes part of a path, so only English is read for it.
QStringList catalogChain(const QString &requested) {
    QStringList chain{"en"};
    // The one spelling catalogs are named by: a language written "pt-br" by
    // hand reads pt-BR.json like any other, and the check of the user's
    // catalogs agrees with this reader on every name.
    const QString language = canonicalLanguage(requested);
    if (language.isEmpty())
        return chain;
    const QString base = language.section('-', 0, 0);
    if (!chain.contains(base))
        chain << base;
    if (!chain.contains(language))
        chain << language;
    return chain;
}

// The first line of Omarchy's language file, when it holds a valid code.
QString languageFromFile(const QString &path) {
    // Only an ordinary file is opened: a named pipe there would hold a
    // hotkey's run for ever.
    if (!QFileInfo(path).isFile())
        return {};
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    // A line of a sane length: the file holds a code, not a novel.
    return canonicalLanguage(QString::fromUtf8(file.readLine(64)).trimmed());
}

// "ru_RU.UTF-8" gives "ru", "pt_BR.UTF-8" gives "pt-BR". A region that only
// repeats the language says nothing a catalog could use, so it is dropped,
// and so is one that is not two letters ("es_419" gives "es"); C and POSIX
// mean no language at all.
QString languageFromLocale(const QString &locale) {
    const QString name = locale.section('.', 0, 0).section('@', 0, 0);
    if (name.isEmpty() || name == "C" || name == "POSIX")
        return {};
    const QString language = name.section('_', 0, 0);
    const QString region = name.section('_', 1);
    if (region.compare(language, Qt::CaseInsensitive) == 0)
        return canonicalLanguage(language);
    const QString withRegion = canonicalLanguage(language + '-' + region);
    return withRegion.isEmpty() ? canonicalLanguage(language) : withRegion;
}

QString defaultLanguageFile(const QProcessEnvironment &environment) {
    const QString home = environment.value("HOME", QDir::homePath());
    return home + "/.config/omarchy/language";
}

} // namespace

Localizer::Localizer() : Localizer(detectLanguage(), ":/i18n", Paths::fromEnvironment().catalogsDir) {}

Localizer::Localizer(const QString &language, const QString &catalogDirectory, const QString &userDirectory)
    : m_language(language) {
    QStringList directories{catalogDirectory};
    if (!userDirectory.isEmpty())
        directories << userDirectory;
    const QHash<QString, QJsonValue> catalogs = readCatalogs(language, directories);
    for (auto entry = catalogs.begin(); entry != catalogs.end(); ++entry) {
        // A counted string has no place in a notification; only plain ones.
        if (entry.value().isString())
            m_strings.insert(entry.key(), entry.value().toString());
    }
}

QString Localizer::t(const QString &english) const { return m_strings.value(english, english); }

QString canonicalLanguage(const QString &code) {
    // Anchored with A and z rather than ^ and $: "$" would also take a line
    // break at the end, and the code becomes part of a file name.
    static const QRegularExpression pattern("\\A([A-Za-z]{2,3})(?:[-_]([A-Za-z]{2}))?\\z");
    const QRegularExpressionMatch match = pattern.match(code);
    if (!match.hasMatch())
        return {};
    const QString language = match.captured(1).toLower();
    const QString region = match.captured(2).toUpper();
    return region.isEmpty() ? language : language + '-' + region;
}

QString Localizer::languageFilePath(const QProcessEnvironment &environment) {
    return defaultLanguageFile(environment);
}

QString Localizer::detectLanguage(const QString &languageFile, const QProcessEnvironment &environment) {
    const QString fromFile =
        languageFromFile(languageFile.isEmpty() ? defaultLanguageFile(environment) : languageFile);
    if (!fromFile.isEmpty())
        return fromFile;
    for (const char *variable : {"LC_ALL", "LC_MESSAGES", "LANG"}) {
        const QString fromLocale = languageFromLocale(environment.value(variable));
        if (!fromLocale.isEmpty())
            return fromLocale;
    }
    return "en";
}

QHash<QString, QJsonValue> readCatalogs(const QString &language, const QStringList &directories) {
    QHash<QString, QJsonValue> strings;
    for (const QString &directory : directories) {
        for (const QString &code : catalogChain(language))
            mergeCatalog(strings, directory + '/' + code + ".json");
    }
    return strings;
}

QStringList userCatalogProblems(const QString &directory) {
    // A catalog is read under exactly one name: the language as Omarchy
    // writes it and ".json" in small letters. "ru.JSON" or "pt-br.json" would
    // never be opened, so they are problems too, not catalogs that are fine.
    static const QRegularExpression catalogName("^[a-z]{2,3}(-[A-Z]{2})?\\.json$");
    QStringList problems;
    // Everything called *.json, folders included: a folder named ru.json is
    // not read either, and its owner should hear of it.
    const QStringList names = QDir(directory).entryList(
        {"*.json"}, QDir::Files | QDir::Dirs | QDir::System | QDir::NoDotAndDotDot, QDir::Name);
    for (const QString &name : names) {
        // The name is the user's own; shown bounded and on one line.
        const QString shown = "i18n/" + singleLine(name, 60);
        if (!catalogName.match(name).hasMatch() || name.endsWith('\n')) {
            problems << QString("%1 is not named after a language, such as ru.json or pt-BR.json, and is never read.")
                            .arg(shown);
            continue;
        }
        QString problem;
        const std::optional<QByteArray> text = readSmallFile(directory + '/' + name, maxSettingsBytes, &problem);
        if (!text) {
            problems << QString("%1 %2.").arg(shown, problem);
            continue;
        }
        const Result<QJsonObject> parsed = parseSettingsText(*text, shown);
        if (!parsed.ok())
            problems << parsed.error().message;
    }
    return problems;
}

} // namespace fixer
