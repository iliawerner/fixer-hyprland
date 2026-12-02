#pragma once

#include <QFileSystemWatcher>
#include <QHash>
#include <QJsonValue>
#include <QLocale>
#include <QString>
#include <QTimer>
#include <QTranslator>

namespace fixer {

// The window's words in the user's language, followed live: Omarchy's
// Translator (MIT, David Heinemeier Hansson) on Fixer's catalogs.
//
// QML writes qsTr("Copy the result") and the English text is the key, so a
// string without a translation simply shows in English. A counted string is
// qsTr("%n operations", "", count), its forms picked by the language's plural
// rules.
//
// The language is the one the notifications use (Localizer::detectLanguage():
// Omarchy's language file, else the system's locale), and the catalogs are the
// same ones: the built-in :/i18n, then the user's own in
// ~/.config/fixer/i18n, which win. Both the language file and the user's
// folder are watched, so a new language or a reworded string shows without a
// restart.
class Translator : public QTranslator {
    Q_OBJECT
    Q_PROPERTY(QString language READ language NOTIFY changed)

public:
    // Empty arguments mean the real places; tests name their own.
    explicit Translator(const QString &userDirectory, const QString &languageFile = {},
                        const QString &catalogDirectory = ":/i18n", QObject *parent = nullptr);

    QString language() const { return m_language; }
    bool isEmpty() const override { return m_strings.isEmpty(); }
    QString translate(const char *context, const char *sourceText, const char *disambiguation = nullptr,
                      int n = -1) const override;

    // The translation of `english`, or `english` itself: for text that C++
    // puts on the screen.
    Q_INVOKABLE QString text(const QString &english) const;

    // Reads the language and the catalogs again now.
    void reload();

    static QString pluralCategory(const QString &language, long long count);
    static QLocale formatLocale(const QString &language);

signals:
    void changed();

private:
    void rearm();

    QString m_userDirectory;
    QString m_languageFile;
    QString m_catalogDirectory;
    QString m_language;
    QHash<QString, QJsonValue> m_strings;
    QFileSystemWatcher m_watcher;
    QTimer m_debounce;
};

} // namespace fixer
