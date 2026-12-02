#include "open.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include "config.h"
#include "hyprland.h"

// The folder of the window program relative to the folder of the fixer
// binary, set by the build ("../libexec/fixer" unless a package says
// otherwise).
#ifndef FIXER_WINDOW_RELATIVE_DIR
#define FIXER_WINDOW_RELATIVE_DIR "../libexec/fixer"
#endif

namespace fixer {

namespace {

bool isProgram(const QString &path) {
    const QFileInfo info(path);
    return info.isFile() && info.isExecutable();
}

} // namespace

QString findWindowProgram(const QString &binaryFolder, const QProcessEnvironment &environment) {
    const QString named = environment.value("FIXER_WINDOW");
    // Absolute, so a name such as ./fixer-window never turns into a bare
    // name that something later looks up on PATH.
    if (!named.isEmpty())
        return isProgram(named) ? QFileInfo(named).absoluteFilePath() : QString();
    if (binaryFolder.isEmpty())
        return {};
    const QString beside = binaryFolder + '/' + windowProgramName;
    if (isProgram(beside))
        return QFileInfo(beside).absoluteFilePath();
    const QString installed = binaryFolder + '/' + FIXER_WINDOW_RELATIVE_DIR + '/' + windowProgramName;
    if (isProgram(installed))
        return QDir::cleanPath(QFileInfo(installed).absoluteFilePath());
    return {};
}

QString openWindowAddress(ProcessRunner &runner, const QProcessEnvironment &environment, const QString &hyprctl) {
    if (environment.value("HYPRLAND_INSTANCE_SIGNATURE").isEmpty())
        return {};
    ProcessSpec spec;
    spec.program = hyprctl;
    spec.arguments = {"clients", "-j"};
    spec.timeoutMs = timing::toolTimeoutMs;
    const ProcessResult reply = runner.run(spec);
    if (!reply.succeeded())
        return {};
    const QJsonDocument document = QJsonDocument::fromJson(reply.output);
    for (const QJsonValue value : document.array()) {
        const QJsonObject client = value.toObject();
        const QString address = client.value("address").toString();
        // The address ends up inside an expression sent to Hyprland, so only
        // one that looks like an address is ever used.
        if (client.value("class").toString() == QLatin1String(windowAppId) && HyprlandDesktop::isValidAddress(address))
            return address;
    }
    return {};
}

QString focusExpression(const QString &address) {
    return QString("hl.dsp.focus({ window = \"address:%1\" })").arg(address);
}

bool focusWindow(ProcessRunner &runner, const QString &address, const QString &hyprctl) {
    if (!HyprlandDesktop::isValidAddress(address))
        return false;
    ProcessSpec spec;
    spec.program = hyprctl;
    spec.arguments = {"dispatch", focusExpression(address)};
    spec.timeoutMs = timing::toolTimeoutMs;
    const ProcessResult reply = runner.run(spec);
    return reply.succeeded() && QString::fromUtf8(reply.output).trimmed() == "ok";
}

} // namespace fixer
