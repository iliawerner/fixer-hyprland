#pragma once

#include <QObject>
#include <QQmlApplicationEngine>
#include <QSize>
#include <QString>
#include <QStringList>

#include <memory>

#include "backend.h"
#include "background.h"
#include "historymodel.h"
#include "paths.h"
#include "result.h"
#include "services.h"
#include "theme.h"
#include "translator.h"

class QQuickWindow;

namespace fixer {

// What a window is made from. The defaults are the real things; a test names
// its own folders and services and runs the background work inline.
struct WindowOptions {
    Paths paths = Paths::fromEnvironment();
    bool builtInOnly = false;     // --builtin: ignore the user's own QML
    QSize size;                   // --size: the first size; empty for the usual one
    QString version;
    QString fixerProgram;         // for `fixer retry`
    QString themeDirectory;       // Omarchy's "current" folder; empty for the real one
    QString hyprctl;              // asked for the window rounding; empty for the real one
    QString languageFile;         // Omarchy's language file; empty for the real one
    int startRow = 0;             // --row: the operation selected at first, 1 for the newest; 0 for the usual one
    QString startMode;            // --show: "help", "key" or "confirm"; empty for the list
    std::shared_ptr<WindowServices> services;   // null for the real ones
    bool inlineWork = false;      // run background work at once, on the calling thread
};

// The window: its parts and the QML that shows them.
//
// The QML is the built-in one, compiled into the program under :/window,
// unless the user keeps their own in ~/.config/fixer/window/Main.qml (written
// there by `fixer open --eject`). Their copy is theirs to change in any way.
// When it does not load, the built-in window opens instead and says so.
//
// The QML sees four objects: `theme`, `translator`, `history` and `backend`.
class WindowApp : public QObject {
    Q_OBJECT

public:
    explicit WindowApp(WindowOptions options, QObject *parent = nullptr);
    ~WindowApp() override;

    // Creates the window. False when not even the built-in QML loaded; the
    // reasons are then in loadErrors().
    bool load();

    QQuickWindow *window() const;
    Theme &theme() { return *m_theme; }
    Translator &translator() { return *m_translator; }
    HistoryModel &history() { return *m_history; }
    Backend &backend() { return *m_backend; }
    // True when the window on screen is the user's own QML.
    bool usesOwnQml() const { return m_usesOwnQml; }
    QStringList loadErrors() const { return m_loadErrors; }

    // Renders the window once history is listed and writes it as a PNG: for
    // looking at the window without a desktop (--grab). False on failure.
    bool grabTo(const QString &file, int timeoutMs = 5000);

    // The window's own QML files as they are compiled in: name → text.
    static QStringList builtInFiles();
    // `fixer open --eject`: copies them to `folder`. A file that is already
    // there is left alone unless `force` is set. Returns the files written.
    static Result<QStringList> eject(const QString &folder, bool force);

private:
    bool loadFrom(const QUrl &url, bool offline);
    void applyStart();

    WindowOptions m_options;
    std::shared_ptr<WindowServices> m_services;
    // Declared in the order they depend on each other; destroyed in reverse,
    // the engine first and the background work last.
    std::unique_ptr<Background> m_background;
    std::unique_ptr<Theme> m_theme;
    std::unique_ptr<Translator> m_translator;
    std::unique_ptr<HistoryModel> m_history;
    std::unique_ptr<Backend> m_backend;
    std::unique_ptr<QQmlApplicationEngine> m_engine;
    bool m_usesOwnQml = false;
    QStringList m_loadErrors;
};

} // namespace fixer
