// Language following is Omarchy's own Translator (MIT, David Heinemeier Hansson).
#include "translator.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>

#include <initializer_list>

#include "localizer.h"
#include "watch.h"

namespace fixer {

Translator::Translator(const QString &userDirectory, const QString &languageFile, const QString &catalogDirectory,
                       QObject *parent)
    : QTranslator(parent),
      m_userDirectory(userDirectory),
      m_languageFile(languageFile.isEmpty() ? Localizer::languageFilePath() : languageFile),
      m_catalogDirectory(catalogDirectory) {
    m_debounce.setSingleShot(true);
    m_debounce.setInterval(80);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, [this] { m_debounce.start(); });
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, [this] { m_debounce.start(); });
    connect(&m_debounce, &QTimer::timeout, this, &Translator::reload);
    reload();
}

namespace {

// The category for a code that has rules of its own here, else nothing.
// CLDR cardinal plural categories for whole counts, for Omarchy's languages
// (the same rules as Omarchy's shell/Commons/Plural.js, with "zh" and "es"
// added for the regions Omarchy does not list).
QString categoryOf(const QString &code, long long count) {
    const long long n = count < 0 ? -count : count, n10 = n % 10, n100 = n % 100;
    const bool millions = n != 0 && n % 1000000 == 0;
    const bool teens = n100 >= 12 && n100 <= 14;
    auto in = [&](std::initializer_list<const char *> codes) {
        for (const char *c : codes)
            if (code == QLatin1String(c))
                return true;
        return false;
    };
    if (in({"ja", "ko", "zh", "zh-CN", "zh-TW", "th", "vi", "id", "ms"})) return "other";
    if (in({"hi", "bn", "fa", "si"})) return n <= 1 ? "one" : "other";
    if (in({"fr", "pt-BR"})) return n <= 1 ? "one" : millions ? "many" : "other";
    if (in({"ca", "es", "es-MX", "it", "pt"})) return n == 1 ? "one" : millions ? "many" : "other";
    if (code == "fil") return (n10 == 4 || n10 == 6 || n10 == 9) ? "other" : "one";
    if (code == "is") return n10 == 1 && n100 != 11 ? "one" : "other";
    if (in({"cs", "sk"})) return n == 1 ? "one" : n >= 2 && n <= 4 ? "few" : "other";
    if (code == "pl") return n == 1 ? "one" : n10 >= 2 && n10 <= 4 && !teens ? "few" : "many";
    if (in({"ru", "uk"})) return n10 == 1 && n100 != 11 ? "one" : n10 >= 2 && n10 <= 4 && !teens ? "few" : "many";
    if (in({"hr", "sr"})) return n10 == 1 && n100 != 11 ? "one" : n10 >= 2 && n10 <= 4 && !teens ? "few" : "other";
    if (code == "sl") return n100 == 1 ? "one" : n100 == 2 ? "two" : n100 >= 3 && n100 <= 4 ? "few" : "other";
    if (code == "lt") return n100 >= 11 && n100 <= 19 ? "other" : n10 == 1 ? "one" : n10 >= 2 ? "few" : "other";
    if (code == "lv") return n10 == 0 || (n100 >= 11 && n100 <= 19) ? "zero" : n10 == 1 ? "one" : "other";
    if (code == "ro") return n == 1 ? "one" : n == 0 || (n100 >= 1 && n100 <= 19) ? "few" : "other";
    if (code == "ar") {
        if (n <= 2) return n == 0 ? "zero" : n == 1 ? "one" : "two";
        return n100 >= 3 && n100 <= 10 ? "few" : n100 >= 11 ? "many" : "other";
    }
    if (code == "he") return n == 1 ? "one" : n == 2 ? "two" : "other";
    if (code == "ga") return n == 1 ? "one" : n == 2 ? "two" : n >= 3 && n <= 6 ? "few" : n >= 7 && n <= 10 ? "many" : "other";
    return {};
}

} // namespace

// The rules of the language as it is written ("pt-BR"), else those of the
// language without its region ("ru-UA" counts like "ru"), else the two forms
// of English and most others. The code may be spelt any way
// canonicalLanguage() reads.
QString Translator::pluralCategory(const QString &language, long long count) {
    const QString code = canonicalLanguage(language);
    for (const QString &candidate : {code, code.section('-', 0, 0)}) {
        const QString category = categoryOf(candidate, count);
        if (!category.isEmpty())
            return category;
    }
    return count == 1 || count == -1 ? "one" : "other";
}

// The locale Omarchy formats this language with, from its registry, so the
// window's numbers and dates match the desktop's; without Omarchy, Qt's own
// locale for the code.
QLocale Translator::formatLocale(const QString &language) {
    QFile registry(qEnvironmentVariable("OMARCHY_PATH") + "/default/i18n/locales.json");
    if (registry.open(QIODevice::ReadOnly)) {
        const QString name = QJsonDocument::fromJson(registry.readAll())
                                 .object().value(language).toObject().value("formatLocale").toString();
        if (!name.isEmpty())
            return QLocale(name);
    }
    return QLocale(language);
}

QString Translator::translate(const char *, const char *sourceText, const char *, int n) const {
    // A null string tells Qt there is no translation, so it shows the English.
    const QJsonValue value = m_strings.value(QString::fromUtf8(sourceText));
    if (value.isString())
        return value.toString();
    if (value.isObject()) {
        const QJsonObject forms = value.toObject();
        const QString form = forms.value(n < 0 ? "other" : pluralCategory(m_language, n)).toString();
        return form.isEmpty() ? forms.value("other").toString() : form;
    }
    return {};
}

QString Translator::text(const QString &english) const {
    const QJsonValue value = m_strings.value(english);
    return value.isString() ? value.toString() : english;
}

void Translator::rearm() {
    // omarchy-language replaces the file, and a first pick creates it; the
    // user's catalogs come and go the same way, and the first one a user
    // writes creates the i18n folder itself. watchPaths() covers all of it.
    QStringList paths{QFileInfo(m_languageFile).absolutePath(), m_languageFile};
    if (!m_userDirectory.isEmpty()) {
        paths << m_userDirectory;
        const QFileInfoList catalogs = QDir(m_userDirectory).entryInfoList({"*.json"}, QDir::Files);
        for (const QFileInfo &catalog : catalogs)
            paths << catalog.absoluteFilePath();
    }
    watchPaths(m_watcher, paths);
}

void Translator::reload() {
    rearm();

    const QString language = Localizer::detectLanguage(m_languageFile);
    QStringList directories{m_catalogDirectory};
    if (!m_userDirectory.isEmpty())
        directories << m_userDirectory;
    const QHash<QString, QJsonValue> strings = readCatalogs(language, directories);
    if (language == m_language && strings == m_strings)
        return;

    m_language = language;
    m_strings = strings;
    // Dates, numbers and Qt's own day and month names follow the language
    // too, and right-to-left languages mirror the window.
    const QLocale locale = formatLocale(language);
    QLocale::setDefault(locale);
    if (qGuiApp)
        QGuiApplication::setLayoutDirection(locale.textDirection());
    emit changed();
}

} // namespace fixer
