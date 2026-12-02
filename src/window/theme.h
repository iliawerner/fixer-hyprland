#pragma once

#include <QColor>
#include <QFileSystemWatcher>
#include <QHash>
#include <QObject>
#include <QProcess>
#include <QString>
#include <QStringList>
#include <QTimer>

#include "windowconfig.h"

namespace fixer {

// How the window looks: the colors of the Omarchy theme, the system's
// monospace font at Omarchy's text size and Hyprland's window rounding, all
// followed live, with whatever window.json sets laid over them.
//
// Colors come from ~/.local/state/omarchy/current/theme/colors.toml, the file
// every Omarchy theme has, and are given to the window as roles:
//
//   role            colors.toml          used for
//   background      background           the window
//   foreground      foreground           ordinary text
//   bright          bright_foreground    titles, the selected operation's text
//   dim             dark_foreground      hints, secondary text
//   accent          accent               the focused frame, key names, the cursor
//   border          muted                the other frames
//   selection       selection            the selected operation, selected text
//   selection_text  foreground           text on that
//   ok / warning / error   green / yellow / red
//
// A theme is free to pick colors that work in a terminal and not here: the
// White theme's dark_foreground is light gray on white. So every text role is
// moved toward the foreground until it can be read on its background; a color
// set in window.json is the user's own choice and is used as it is.
//
// Without Omarchy there is no colors.toml, and a built-in dark or light
// palette is used, whichever the system asks for.
class Theme : public QObject {
    Q_OBJECT
    Q_PROPERTY(QColor background READ background NOTIFY changed)
    Q_PROPERTY(QColor foreground READ foreground NOTIFY changed)
    Q_PROPERTY(QColor bright READ bright NOTIFY changed)
    Q_PROPERTY(QColor dim READ dim NOTIFY changed)
    Q_PROPERTY(QColor accent READ accent NOTIFY changed)
    Q_PROPERTY(QColor border READ border NOTIFY changed)
    Q_PROPERTY(QColor selection READ selection NOTIFY changed)
    Q_PROPERTY(QColor selectionText READ selectionText NOTIFY changed)
    Q_PROPERTY(QColor ok READ ok NOTIFY changed)
    Q_PROPERTY(QColor warning READ warning NOTIFY changed)
    Q_PROPERTY(QColor error READ error NOTIFY changed)
    Q_PROPERTY(bool dark READ dark NOTIFY changed)
    Q_PROPERTY(QString fontFamily READ fontFamily NOTIFY changed)
    Q_PROPERTY(int fontSize READ fontSize NOTIFY changed)
    // The cell of the font: the window is laid out in characters and lines,
    // like a terminal.
    Q_PROPERTY(qreal cellWidth READ cellWidth NOTIFY changed)
    Q_PROPERTY(int lineHeight READ lineHeight NOTIFY changed)
    Q_PROPERTY(int radius READ radius NOTIFY changed)
    Q_PROPERTY(int borderWidth READ borderWidth NOTIFY changed)
    Q_PROPERTY(int listWidth READ listWidth NOTIFY changed)

public:
    // `currentDirectory` is Omarchy's "current" folder; empty means the real
    // one, ~/.local/state/omarchy/current. `hyprctl` is the program asked for
    // the rounding; empty means the real one inside a Hyprland session and
    // none in a test that named a folder.
    explicit Theme(const QString &currentDirectory = {}, const QString &hyprctl = {}, QObject *parent = nullptr);
    ~Theme() override;

    QColor background() const { return color("background"); }
    QColor foreground() const { return color("foreground"); }
    QColor bright() const { return color("bright"); }
    QColor dim() const { return color("dim"); }
    QColor accent() const { return color("accent"); }
    QColor border() const { return color("border"); }
    QColor selection() const { return color("selection"); }
    QColor selectionText() const { return color("selection_text"); }
    QColor ok() const { return color("ok"); }
    QColor warning() const { return color("warning"); }
    QColor error() const { return color("error"); }
    bool dark() const { return m_dark; }
    QString fontFamily() const { return m_fontFamily; }
    int fontSize() const { return m_fontSize; }
    qreal cellWidth() const { return m_cellWidth; }
    int lineHeight() const { return m_lineHeight; }
    int radius() const { return m_config.radius >= 0 ? m_config.radius : m_rounding; }
    int borderWidth() const { return m_config.borderWidth; }
    int listWidth() const { return m_config.listWidth; }

    QColor color(const QString &role) const { return m_colors.value(role); }

    // Lays the settings of window.json over the theme.
    void setConfig(const WindowConfig &config);
    // What in the settings could not be used: a color that names nothing in
    // the theme. Sentences for the window's status line.
    QStringList problems() const { return m_problems; }

    // Asks Hyprland for its rounding again. The window calls it when it gets
    // the focus, which is when a changed setting would be noticed.
    Q_INVOKABLE void refreshRounding();

    // The colors of a colors.toml: every `name = "#rrggbb"` line, and `mode`.
    static QHash<QString, QString> readColors(const QString &path);
    // `base-size` of the [font] section of a theme's shell.toml, or 0.
    static int readBaseSize(const QString &path);
    // The WCAG contrast ratio of two colors, 1 to 21.
    static double contrast(const QColor &first, const QColor &second);
    // `color`, moved toward `toward` just far enough to reach `minimum`
    // contrast on `background`. Unchanged when it already has it.
    static QColor readable(const QColor &color, const QColor &background, const QColor &toward, double minimum);
    // The built-in palette, in the names of colors.toml.
    static QHash<QString, QString> fallbackColors(bool dark);

signals:
    void changed();

private:
    void reload();
    void rebuild();

    QString m_directory;
    QHash<QString, QString> m_theme;      // colors.toml, or the built-in palette
    QHash<QString, QColor> m_colors;      // by role
    QStringList m_problems;
    WindowConfig m_config;
    bool m_dark = true;
    QString m_fontFamily;
    int m_fontSize = 13;
    qreal m_cellWidth = 8;
    int m_lineHeight = 16;
    int m_baseSize = 0;                   // from shell.toml; 0 when there is none
    int m_rounding = 0;                   // from Hyprland

    QFileSystemWatcher m_watcher;
    QTimer m_debounce;
    QString m_hyprctl;
    QProcess m_roundingProcess;
    QTimer m_roundingPoll;
    QTimer m_roundingTimeout;
};

} // namespace fixer
