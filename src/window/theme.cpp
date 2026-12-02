// Theme watching follows Omacut (MIT, David Heinemeier Hansson).
#include "theme.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QStyleHints>

#include <cmath>

#include "jsonc.h"
#include "watch.h"

namespace fixer {

namespace {

// How well each kind of text must stand out from what is behind it, as WCAG
// contrast ratios: body text, secondary text, short colored words, frames.
constexpr double textContrast = 4.5;
constexpr double dimContrast = 3.5;
constexpr double markContrast = 3.0;
constexpr double frameContrast = 1.5;
constexpr double selectionContrast = 1.2;

constexpr int fallbackFontSize = 13;
constexpr int roundingPollMs = 5000;
// The text of one of the theme's files; empty when there is none. Read like
// a settings file: an ordinary file of at most a megabyte, nothing else.
QString themeText(const QString &path) {
    return QString::fromUtf8(readSmallFile(path).value_or(QByteArray()));
}

double channel(double value) {
    return value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4);
}

double luminance(const QColor &color) {
    return 0.2126 * channel(color.redF()) + 0.7152 * channel(color.greenF()) + 0.0722 * channel(color.blueF());
}

QColor mixed(const QColor &from, const QColor &to, double share) {
    return QColor::fromRgbF(float(from.redF() + (to.redF() - from.redF()) * share),
                            float(from.greenF() + (to.greenF() - from.greenF()) * share),
                            float(from.blueF() + (to.blueF() - from.blueF()) * share));
}

// Black or white, whichever stands out more from `background`.
QColor extremeFor(const QColor &background) {
    const QColor black(Qt::black);
    const QColor white(Qt::white);
    return Theme::contrast(white, background) >= Theme::contrast(black, background) ? white : black;
}

QColor parsed(const QString &text, const QColor &fallback) {
    const QColor color = QColor::fromString(text);
    return color.isValid() ? color : fallback;
}

} // namespace

Theme::Theme(const QString &currentDirectory, const QString &hyprctl, QObject *parent)
    : QObject(parent),
      m_directory(currentDirectory.isEmpty() ? QDir::homePath() + "/.local/state/omarchy/current"
                                             : currentDirectory) {
    m_debounce.setSingleShot(true);
    m_debounce.setInterval(80);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, [this] { m_debounce.start(); });
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, [this] { m_debounce.start(); });
    connect(&m_debounce, &QTimer::timeout, this, &Theme::reload);

    // Corners follow Hyprland's effective rounding, which themes and personal
    // overrides can both set, so hyprctl is asked rather than a file read.
    // Without Hyprland the corners stay sharp, like Omarchy's default.
    m_hyprctl = !hyprctl.isEmpty() ? hyprctl
              : currentDirectory.isEmpty() && !qEnvironmentVariableIsEmpty("HYPRLAND_INSTANCE_SIGNATURE")
                  ? QStandardPaths::findExecutable("hyprctl") : QString();
    m_roundingTimeout.setSingleShot(true);
    m_roundingTimeout.setInterval(500);
    connect(&m_roundingTimeout, &QTimer::timeout, &m_roundingProcess, &QProcess::kill);
    connect(&m_roundingProcess, &QProcess::errorOccurred, this, [this] { m_roundingTimeout.stop(); });
    connect(&m_roundingProcess, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        m_roundingTimeout.stop();
        const QJsonValue value =
            QJsonDocument::fromJson(m_roundingProcess.readAllStandardOutput()).object().value("int");
        if (code != 0 || status != QProcess::NormalExit || !value.isDouble() || value.toInt(-1) < 0)
            return;
        const int rounding = qMin(value.toInt(), 40);
        if (rounding != m_rounding) {
            m_rounding = rounding;
            emit changed();
        }
    });
    m_roundingPoll.setInterval(roundingPollMs);
    connect(&m_roundingPoll, &QTimer::timeout, this, &Theme::refreshRounding);
    if (!m_hyprctl.isEmpty())
        m_roundingPoll.start();
    reload();
}

Theme::~Theme() {
    if (m_roundingProcess.state() != QProcess::NotRunning) {
        m_roundingProcess.kill();
        m_roundingProcess.waitForFinished(1000);
    }
}

void Theme::refreshRounding() {
    if (m_hyprctl.isEmpty() || m_roundingProcess.state() != QProcess::NotRunning)
        return;
    m_roundingProcess.start(m_hyprctl, {"-j", "getoption", "decoration:rounding"});
    m_roundingTimeout.start();
}

QHash<QString, QString> Theme::readColors(const QString &path) {
    QHash<QString, QString> colors;
    const QString text = themeText(path);
    static const QRegularExpression color("^\\s*([a-z][a-z_0-9]*)\\s*=\\s*[\"'](#[0-9a-fA-F]{6})[\"']",
                                          QRegularExpression::MultilineOption);
    QRegularExpressionMatchIterator matches = color.globalMatch(text);
    while (matches.hasNext()) {
        const QRegularExpressionMatch match = matches.next();
        colors.insert(match.captured(1), match.captured(2));
    }
    static const QRegularExpression mode("^\\s*mode\\s*=\\s*[\"'](dark|light)[\"']",
                                         QRegularExpression::MultilineOption);
    const QRegularExpressionMatch found = mode.match(text);
    if (found.hasMatch())
        colors.insert("mode", found.captured(1));
    return colors;
}

int Theme::readBaseSize(const QString &path) {
    static const QRegularExpression section("^\\s*\\[([^\\]]+)\\]");
    static const QRegularExpression baseSize("^\\s*base-size\\s*=\\s*([0-9]{1,3})\\b");
    bool inFont = false;
    const QStringList lines = themeText(path).split('\n');
    for (const QString &line : lines) {
        const QRegularExpressionMatch header = section.match(line);
        if (header.hasMatch()) {
            inFont = header.captured(1).trimmed() == "font";
            continue;
        }
        const QRegularExpressionMatch size = baseSize.match(line);
        if (inFont && size.hasMatch()) {
            const int value = size.captured(1).toInt();
            return value >= 6 && value <= 72 ? value : 0;
        }
    }
    return 0;
}

double Theme::contrast(const QColor &first, const QColor &second) {
    const double a = luminance(first);
    const double b = luminance(second);
    return (qMax(a, b) + 0.05) / (qMin(a, b) + 0.05);
}

QColor Theme::readable(const QColor &color, const QColor &background, const QColor &toward, double minimum) {
    if (contrast(color, background) >= minimum)
        return color;
    // The color it is moved toward must itself be readable there; otherwise
    // black or white is, whichever is further from the background.
    const QColor target = contrast(toward, background) >= minimum ? toward : extremeFor(background);
    double low = 0.0;
    double high = 1.0;
    for (int step = 0; step < 12; ++step) {
        const double middle = (low + high) / 2;
        if (contrast(mixed(color, target, middle), background) >= minimum)
            high = middle;
        else
            low = middle;
    }
    return mixed(color, target, high);
}

QHash<QString, QString> Theme::fallbackColors(bool dark) {
    if (dark) {
        return {
            {"mode", "dark"},          {"background", "#111111"},        {"foreground", "#d4d4d4"},
            {"bright_foreground", "#ffffff"}, {"dark_foreground", "#8a8a8a"}, {"accent", "#ffd60a"},
            {"muted", "#3a3a3a"},      {"selection", "#2e2e2e"},         {"red", "#ff6b6b"},
            {"yellow", "#e5c07b"},     {"green", "#98c379"},
        };
    }
    return {
        {"mode", "light"},         {"background", "#fafafa"},        {"foreground", "#2a2a2a"},
        {"bright_foreground", "#000000"}, {"dark_foreground", "#6f6f6f"}, {"accent", "#0a66d6"},
        {"muted", "#c8c8c8"},      {"selection", "#dcdcdc"},         {"red", "#c62828"},
        {"yellow", "#a36a00"},     {"green", "#2e7d32"},
    };
}

void Theme::setConfig(const WindowConfig &config) {
    m_config = config;
    rebuild();
}

void Theme::reload() {
    refreshRounding();
    // A theme switch replaces symlinks and files, so the folders above them
    // are watched too and everything is watched again after every change;
    // and where Omarchy is not installed yet, the nearest folder that exists,
    // so installing it later needs no restart.
    watchPaths(m_watcher, {QFileInfo(m_directory).absolutePath(), m_directory, m_directory + "/theme",
                           m_directory + "/theme/colors.toml", m_directory + "/theme/shell.toml"});

    m_theme = readColors(m_directory + "/theme/colors.toml");
    m_baseSize = readBaseSize(m_directory + "/theme/shell.toml");
    rebuild();
}

void Theme::rebuild() {
    m_problems.clear();

    // A theme without the two colors everything else is measured against is
    // no theme: the built-in palette then, dark unless the system asks for a
    // light one.
    QHash<QString, QString> palette = m_theme;
    if (!palette.contains("background") || !palette.contains("foreground")) {
        const bool light = QGuiApplication::styleHints()->colorScheme() == Qt::ColorScheme::Light;
        palette = fallbackColors(!light);
    }

    const QColor background = parsed(palette.value("background"), QColor("#111111"));
    const QString mode = palette.value("mode");
    m_dark = mode == "dark" || (mode != "light" && luminance(background) < 0.4);
    const QColor extreme = extremeFor(background);

    QHash<QString, QColor> colors;
    colors["background"] = background;
    const QColor foreground = readable(parsed(palette.value("foreground"), extreme), background, extreme, textContrast);
    colors["foreground"] = foreground;
    colors["bright"] =
        readable(parsed(palette.value("bright_foreground"), foreground), background, extreme, textContrast);
    colors["dim"] = readable(parsed(palette.value("dark_foreground"), foreground), background, foreground, dimContrast);
    colors["accent"] = readable(parsed(palette.value("accent"), foreground), background, foreground, markContrast);
    colors["border"] = readable(parsed(palette.value("muted"), colors["dim"]), background, foreground, frameContrast);
    const QColor selection = readable(parsed(palette.value("selection"), mixed(background, foreground, 0.2)),
                                      background, foreground, selectionContrast);
    colors["selection"] = selection;
    colors["selection_text"] = readable(foreground, selection, extremeFor(selection), textContrast);
    colors["ok"] = readable(parsed(palette.value("green"), foreground), background, foreground, markContrast);
    colors["warning"] = readable(parsed(palette.value("yellow"), foreground), background, foreground, markContrast);
    colors["error"] = readable(parsed(palette.value("red"), foreground), background, foreground, markContrast);

    // What window.json sets is used as it is: "#rrggbb", or the name of a
    // color of the theme, which then changes with the theme.
    for (auto setting = m_config.colors.constBegin(); setting != m_config.colors.constEnd(); ++setting) {
        const QString &value = setting.value();
        if (value.startsWith('#')) {
            const QColor color = QColor::fromString(value);
            if (color.isValid())
                colors[setting.key()] = color;
        } else if (palette.contains(value) && value != "mode") {
            colors[setting.key()] = parsed(palette.value(value), colors.value(setting.key()));
        } else {
            m_problems << QString("window.json: color_%1 names \"%2\", which the theme does not have.")
                              .arg(setting.key(), value);
        }
    }
    m_colors = colors;

    const QString systemFamily = QFontDatabase::systemFont(QFontDatabase::FixedFont).family();
    m_fontFamily = systemFamily;
    if (!m_config.fontFamily.isEmpty()) {
        if (QFontDatabase::hasFamily(m_config.fontFamily))
            m_fontFamily = m_config.fontFamily;
        else
            m_problems << QString("window.json: the font \"%1\" is not installed.").arg(m_config.fontFamily);
    }
    m_fontSize = m_config.fontSize > 0 ? m_config.fontSize : m_baseSize > 0 ? m_baseSize : fallbackFontSize;

    QFont font(m_fontFamily);
    font.setPixelSize(m_fontSize);
    const QFontMetricsF metrics(font);
    m_cellWidth = qMax(1.0, metrics.horizontalAdvance(QLatin1Char('M')));
    m_lineHeight = qMax(1, int(std::ceil(metrics.height())));

    emit changed();
}

} // namespace fixer
