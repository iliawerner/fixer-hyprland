#include "hyprland.h"

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QRegularExpression>
#include <QStandardPaths>

#include <utility>

#include "textutil.h"

namespace fixer {
namespace {

const QString textMimeType = "text/plain;charset=utf-8";
const QString writeFailedMessage = "The clipboard could not be written.";
const QString signatureVariable = "HYPRLAND_INSTANCE_SIGNATURE";
// What hyprctl answers when a Lua expression yields no dispatcher: the window
// did not match in a press, or the probe of diagnose() found the Lua API.
const QString noDispatcherAnswer = "expected a dispatcher";
// An expression that yields no dispatcher, so it can never send anything.
const QString dispatcherProbe = "(function() return nil end)()";

// ---- Programs ---------------------------------------------------------------

ProcessResult runTool(ProcessRunner &runner, const QString &program, const QStringList &arguments,
                      const QByteArray &input = {}, bool discardOutput = false) {
    ProcessSpec spec;
    spec.program = program;
    spec.arguments = arguments;
    spec.input = input;
    spec.timeoutMs = timing::toolTimeoutMs;
    spec.discardOutput = discardOutput;
    return runner.run(spec);
}

QString toolName(const QString &tool) { return QFileInfo(tool).fileName(); }

// What hyprctl said: it answers on stdout, its errors included. stderr is the
// fallback for a hyprctl that cannot reach the compositor at all.
QString answerOf(const ProcessResult &result) {
    const QString output = QString::fromUtf8(result.output).trimmed();
    return output.isEmpty() ? QString::fromUtf8(result.errorOutput).trimmed() : output;
}

// A short technical phrase about a hyprctl run that did not succeed. hyprctl's
// error answers carry no user text, so the answer may go into a detail.
QString hyprctlFailure(const QString &tool, const ProcessResult &result) {
    const QString name = toolName(tool);
    if (!result.started)
        return name + " could not be run";
    if (result.timedOut)
        return name + " did not answer";
    const QString answer = singleLine(answerOf(result), 200);
    if (answer.isEmpty())
        return QString("%1 exited with code %2").arg(name).arg(result.exitCode);
    return QString("%1 exited with code %2: %3").arg(name).arg(result.exitCode).arg(answer);
}

// The same for a clipboard tool. Its output may be the user's text, so only
// the exit code goes into the detail.
QString clipboardFailure(const QString &tool, const ProcessResult &result) {
    const QString name = toolName(tool);
    if (!result.started)
        return name + " could not be run";
    if (result.timedOut)
        return name + " did not answer";
    return QString("%1 exited with code %2").arg(name).arg(result.exitCode);
}

// ---- The session ------------------------------------------------------------

// A tool given with a path (tests do that) is looked at directly; a bare name
// is searched on the PATH of the environment the desktop was made with, so the
// answer belongs to that environment and not to whoever runs the test.
bool toolAvailable(const QString &tool, const QProcessEnvironment &environment) {
    if (tool.isEmpty())
        return false;
    if (tool.contains('/')) {
        const QFileInfo info(tool);
        return info.isFile() && info.isExecutable();
    }
    const QStringList directories = environment.value("PATH").split(':', Qt::SkipEmptyParts);
    return !QStandardPaths::findExecutable(tool, directories).isEmpty();
}

QString joinedNames(const QStringList &names) {
    if (names.size() <= 1)
        return names.value(0);
    return QStringList(names.mid(0, names.size() - 1)).join(", ") + " and " + names.last();
}

std::optional<Error> signatureProblem(const QProcessEnvironment &environment) {
    if (!environment.value(signatureVariable).isEmpty())
        return std::nullopt;
    QString desktop = singleLine(environment.value("XDG_CURRENT_DESKTOP"), 60);
    if (desktop.isEmpty())
        desktop = "unknown";
    return Error{ErrorCode::Unsupported,
                 QString("Fixer works only on Hyprland. This session is \"%1\".").arg(desktop),
                 signatureVariable + " is not set"};
}

QStringList missingTools(const QProcessEnvironment &environment, const QStringList &tools) {
    QStringList missing;
    for (const QString &tool : tools)
        if (!toolAvailable(tool, environment))
            missing << toolName(tool);
    return missing;
}

QString notInstalled(const QStringList &missing) {
    return QString("%1 %2 not installed").arg(joinedNames(missing), missing.size() == 1 ? "is" : "are");
}

std::optional<Error> sessionProblem(const QProcessEnvironment &environment, const HyprlandTools &tools) {
    if (std::optional<Error> problem = signatureProblem(environment))
        return problem;
    const QStringList missing = missingTools(environment, {tools.hyprctl, tools.wlCopy, tools.wlPaste});
    if (missing.isEmpty())
        return std::nullopt;
    return Error{ErrorCode::MissingTool,
                 QString("Fixer cannot work in this Hyprland session. Not installed: %1.").arg(missing.join(", ")),
                 "wl-copy and wl-paste come with wl-clipboard"};
}

// ---- Clipboard types --------------------------------------------------------

const QStringList &plainTextTypes() {
    static const QStringList types{"text/plain;charset=utf-8", "text/plain", "UTF8_STRING", "STRING", "TEXT"};
    return types;
}

// A file manager offers its file list next to plain text (the paths); saving
// only the text would turn copied files into a line of paths.
const QStringList &fileListTypes() {
    static const QStringList types{"text/uri-list", "x-special/gnome-copied-files"};
    return types;
}

bool offersAny(const QStringList &offered, const QStringList &wanted) {
    for (const QString &type : wanted)
        if (offered.contains(type))
            return true;
    return false;
}

QStringList typesFromListing(const QByteArray &listing) {
    QStringList types;
    for (const QString &line : QString::fromUtf8(listing).split('\n')) {
        const QString type = line.trimmed();
        if (!type.isEmpty())
            types << type;
    }
    return types;
}

Error readError(const QString &message, const QString &tool, const ProcessResult &result) {
    return Error{ErrorCode::Clipboard, message, clipboardFailure(tool, result)};
}

// ---- Key codes --------------------------------------------------------------

bool isAutomatic(const QString &setting) {
    return setting.isEmpty() || setting.compare("auto", Qt::CaseInsensitive) == 0;
}

struct LayoutKeys {
    LatinKeycodes codes;
    QString source;
};

// The codes of c and v on the main keyboard, with a phrase for `fixer doctor`
// that says where they came from.
LayoutKeys keysFromLayout(ProcessRunner &runner, const QString &hyprctl) {
    const ProcessResult devices = runTool(runner, hyprctl, {"devices", "-j"});
    if (!devices.succeeded())
        return {LatinKeycodes{}, "default: keyboards unavailable"};
    const Result<KeyboardLayout> keyboard = HyprlandDesktop::parseMainKeyboard(devices.output);
    if (!keyboard.ok())
        return {LatinKeycodes{}, "default: no keyboard found"};
    const LatinKeycodes codes = resolveLatinKeycodes(keyboard.value());
    if (!codes.resolved)
        return {codes, "default: keymap unavailable"};
    const QString name = codes.layoutName.isEmpty() ? keyboard.value().layout : codes.layoutName;
    return {codes, "layout " + singleLine(name, 80)};
}

QString codeSpec(int keycode) { return "code:" + QString::number(keycode); }

// ---- diagnose() -------------------------------------------------------------

DesktopCheck sessionCheck(const QProcessEnvironment &environment) {
    if (const std::optional<Error> problem = signatureProblem(environment))
        return {"session", CheckLevel::Problem, problem->message, "Start Fixer from a Hyprland session."};
    return {"session", CheckLevel::Ok, "This is a Hyprland session.", {}};
}

QString versionFrom(const QByteArray &json) {
    const QString version = QJsonDocument::fromJson(json).object().value("version").toString();
    return version.isEmpty() ? QString("of an unknown version") : singleLine(version, 40);
}

// The version, then whether the Lua dispatcher API is there. hyprlang, the
// legacy configuration, takes the probe for a dispatcher name it does not know.
DesktopCheck compositorCheck(ProcessRunner &runner, const QString &hyprctl) {
    const ProcessResult version = runTool(runner, hyprctl, {"version", "-j"});
    if (!version.succeeded())
        return {"compositor", CheckLevel::Problem,
                QString("Hyprland did not answer (%1).").arg(hyprctlFailure(hyprctl, version)),
                "Make sure Hyprland is running and hyprctl is installed."};
    const QString name = "Hyprland " + versionFrom(version.output);
    const ProcessResult probe = runTool(runner, hyprctl, {"dispatch", dispatcherProbe});
    if (!probe.started || probe.timedOut)
        return {"compositor", CheckLevel::Problem,
                QString("%1 did not answer the dispatcher check (%2).").arg(name, hyprctlFailure(hyprctl, probe)),
                "Make sure Hyprland is running."};
    if (answerOf(probe).contains(noDispatcherAnswer))
        return {"compositor", CheckLevel::Ok, name + " runs the Lua configuration.", {}};
    return {"compositor", CheckLevel::Problem,
            name + " runs the legacy configuration, which Fixer does not support yet.",
            "Fixer sends keys through the Lua dispatcher API of Hyprland's Lua configuration (Omarchy 4 and newer)."};
}

DesktopCheck clipboardCheck(ProcessRunner &runner, const HyprlandTools &tools,
                            const QProcessEnvironment &environment) {
    const QStringList missing = missingTools(environment, {tools.wlCopy, tools.wlPaste});
    if (!missing.isEmpty())
        return {"clipboard", CheckLevel::Problem, notInstalled(missing) + ".", "Install wl-clipboard."};
    // The one wl-copy run with pipes: --help prints and exits without leaving
    // the child that owns a selection, and its output is the whole point.
    const ProcessResult help = runTool(runner, tools.wlCopy, {"--help"});
    if (!help.started || help.timedOut)
        return {"clipboard", CheckLevel::Problem,
                QString("wl-copy did not answer (%1).").arg(clipboardFailure(tools.wlCopy, help)),
                "Reinstall wl-clipboard."};
    if (!(help.output + help.errorOutput).contains("--sensitive"))
        return {"clipboard", CheckLevel::Problem,
                "wl-copy does not support --sensitive, so clipboard managers would keep what Fixer copies.",
                "Update wl-clipboard to version 2.2 or newer."};
    return {"clipboard", CheckLevel::Ok, "wl-copy and wl-paste are installed, and wl-copy supports --sensitive.", {}};
}

DesktopCheck keysCheck(const HyprlandDesktop::KeySpecs &specs) {
    for (const QString &spec : {specs.copy, specs.paste})
        if (!isValidKeySpec(spec))
            return {"keys", CheckLevel::Problem,
                    QString("The key setting \"%1\" is not valid.").arg(singleLine(spec, 40)),
                    "Set copy_key and paste_key in config.json to \"auto\" or \"code:<number>\"."};
    const QString message =
        QString("Copy is sent as %1 and Paste as %2 (%3).").arg(specs.copy, specs.paste, specs.source);
    if (specs.source.contains("default:"))
        return {"keys", CheckLevel::Warning, message,
                "If Copy or Paste does nothing, set copy_key and paste_key in config.json."};
    return {"keys", CheckLevel::Ok, message, {}};
}

} // namespace

std::optional<Error> hyprlandSessionProblem(const QProcessEnvironment &environment) {
    return sessionProblem(environment, HyprlandTools{});
}

HyprlandDesktop::HyprlandDesktop(ProcessRunner &runner, const Config &config, HyprlandTools tools,
                                 const QProcessEnvironment &environment)
    : m_runner(runner), m_config(config), m_tools(std::move(tools)), m_environment(environment) {}

std::optional<Error> HyprlandDesktop::unavailableReason() const {
    return sessionProblem(m_environment, m_tools);
}

QList<DesktopCheck> HyprlandDesktop::diagnose() {
    return {sessionCheck(m_environment), compositorCheck(m_runner, m_tools.hyprctl),
            clipboardCheck(m_runner, m_tools, m_environment), keysCheck(keySpecs())};
}

// ---- Window -----------------------------------------------------------------

Result<WindowInfo> HyprlandDesktop::activeWindow() {
    const ProcessResult reply = runTool(m_runner, m_tools.hyprctl, {"activewindow", "-j"});
    if (!reply.succeeded())
        return Error{ErrorCode::Unsupported, "Hyprland did not report the active window.",
                     hyprctlFailure(m_tools.hyprctl, reply)};
    return parseActiveWindow(reply.output);
}

bool HyprlandDesktop::isTerminal(const WindowInfo &window) const {
    if (window.tags.contains("terminal"))
        return true;
    for (const QString &terminalClass : m_config.terminalClasses)
        if (window.windowClass.compare(terminalClass, Qt::CaseInsensitive) == 0)
            return true;
    return false;
}

Result<WindowInfo> HyprlandDesktop::parseActiveWindow(const QByteArray &json) {
    const Error noWindow{ErrorCode::NoActiveWindow, "There is no active window.", {}};
    const QJsonDocument document = QJsonDocument::fromJson(json);
    if (!document.isObject())
        return noWindow;
    const QJsonObject object = document.object();
    WindowInfo window;
    window.address = object.value("address").toString();
    if (window.address.isEmpty())
        return noWindow;
    window.windowClass = object.value("class").toString();
    window.title = object.value("title").toString();
    for (const QJsonValue &value : object.value("tags").toArray()) {
        QString tag = value.toString();
        if (tag.endsWith('*'))
            tag.chop(1);
        if (!tag.isEmpty())
            window.tags << tag;
    }
    return window;
}

// ---- Keys -------------------------------------------------------------------

bool HyprlandDesktop::isValidAddress(const QString &address) {
    // Anchored with \A and \z: a plain `$` would also accept a trailing
    // newline, and the address goes into a Lua string.
    static const QRegularExpression pattern(QRegularExpression::anchoredPattern("0x[0-9a-fA-F]{1,16}"));
    return pattern.match(address).hasMatch();
}

QString HyprlandDesktop::modifiersFor(Key key) {
    switch (key) {
    case Key::Copy:
    case Key::Paste:
        return "CTRL";
    case Key::TerminalCopy:
    case Key::TerminalPaste:
        return "CTRL SHIFT";
    }
    return "CTRL";
}

QString HyprlandDesktop::pressExpression(const QString &address, const QString &modifiers, const QString &keySpec) {
    return QString("(function() local w = hl.get_active_window(); if w and tostring(w.address) == \"%1\" then "
                   "return hl.dsp.send_key_state({ mods = \"%2\", key = \"%3\", state = \"down\" }) end end)()")
        .arg(address, modifiers, keySpec);
}

QString HyprlandDesktop::releaseExpression(const QString &modifiers, const QString &keySpec) {
    return QString("hl.dsp.send_key_state({ mods = \"%1\", key = \"%2\", state = \"up\" })").arg(modifiers, keySpec);
}

KeyPress HyprlandDesktop::classifyDispatchReply(const ProcessResult &reply) {
    if (!reply.started)
        return {KeyPress::Status::Rejected, "hyprctl could not be run"};
    // Asked, and no answer in time: Hyprland may have pressed the key, or may
    // press it once it gets to the request.
    if (reply.timedOut)
        return {KeyPress::Status::Unconfirmed, "hyprctl did not answer"};
    const bool saidOk = QString::fromUtf8(reply.output).trimmed() == "ok";
    if (reply.exitCode == 0 && saidOk)
        return {KeyPress::Status::Sent, {}};
    const QString answer = answerOf(reply);
    if (answer.contains(noDispatcherAnswer))
        return {KeyPress::Status::WindowChanged, {}};
    // A hyprctl that crashed, one that said "ok" and then failed, or no
    // answer at all says nothing either way about the key.
    if (reply.exitCode < 0)
        return {KeyPress::Status::Unconfirmed,
                answer.isEmpty() ? QString("hyprctl ended abnormally")
                                 : singleLine("hyprctl ended abnormally: " + answer, 200)};
    if (saidOk)
        return {KeyPress::Status::Unconfirmed, QString("hyprctl said ok and exited with code %1").arg(reply.exitCode)};
    if (answer.isEmpty())
        return {KeyPress::Status::Unconfirmed, QString("hyprctl gave no answer (exit code %1)").arg(reply.exitCode)};
    // Hyprland's own error: the expression failed before a key went out.
    return {KeyPress::Status::Rejected, singleLine(answer, 200)};
}

KeyPress HyprlandDesktop::pressKey(Key key, const QString &windowAddress) {
    // Both values are checked before they are placed in a Lua string, so
    // neither can end the string and add code of its own.
    if (!isValidAddress(windowAddress))
        return {KeyPress::Status::Rejected, "invalid window address"};
    const QString keySpec = keySpecFor(key);
    if (!isValidKeySpec(keySpec))
        return {KeyPress::Status::Rejected, "invalid key setting"};
    const ProcessResult reply = runTool(m_runner, m_tools.hyprctl,
                                        {"dispatch", pressExpression(windowAddress, modifiersFor(key), keySpec)});
    return classifyDispatchReply(reply);
}

void HyprlandDesktop::releaseKey(Key key) {
    const QString keySpec = keySpecFor(key);
    if (!isValidKeySpec(keySpec))
        return; // pressKey() refused the same spec, so nothing is down.
    const QStringList arguments{"dispatch", releaseExpression(modifiersFor(key), keySpec)};
    // A release that is not confirmed is sent once more: a key left down
    // repeats in the user's window until they press it themselves. After the
    // second failure there is nobody left to tell, and the next real press of
    // that key releases it.
    for (int attempt = 0; attempt < 2; ++attempt) {
        const ProcessResult reply = runTool(m_runner, m_tools.hyprctl, arguments);
        if (classifyDispatchReply(reply).status == KeyPress::Status::Sent)
            return;
    }
}

HyprlandDesktop::KeySpecs HyprlandDesktop::keySpecs() {
    if (m_keySpecs)
        return *m_keySpecs;
    KeySpecs specs;
    const bool copyAutomatic = isAutomatic(m_config.copyKey);
    const bool pasteAutomatic = isAutomatic(m_config.pasteKey);
    if (!copyAutomatic)
        specs.copy = m_config.copyKey;
    if (!pasteAutomatic)
        specs.paste = m_config.pasteKey;
    if (copyAutomatic || pasteAutomatic) {
        const LayoutKeys found = keysFromLayout(m_runner, m_tools.hyprctl);
        if (copyAutomatic)
            specs.copy = codeSpec(found.codes.c);
        if (pasteAutomatic)
            specs.paste = codeSpec(found.codes.v);
        specs.source = copyAutomatic && pasteAutomatic ? found.source : "settings, " + found.source;
    } else {
        specs.source = "settings";
    }
    m_keySpecs = specs;
    return specs;
}

QString HyprlandDesktop::keySpecFor(Key key) {
    const KeySpecs specs = keySpecs();
    return key == Key::Copy || key == Key::TerminalCopy ? specs.copy : specs.paste;
}

Result<KeyboardLayout> HyprlandDesktop::parseMainKeyboard(const QByteArray &devicesJson) {
    const QJsonDocument document = QJsonDocument::fromJson(devicesJson);
    if (!document.isObject())
        return Error{ErrorCode::Unsupported, "The keyboard list from Hyprland could not be read.", {}};
    const QJsonArray keyboards = document.object().value("keyboards").toArray();
    if (keyboards.isEmpty())
        return Error{ErrorCode::Unsupported, "Hyprland reports no keyboard.", {}};
    // The main keyboard is the one Hyprland applies its layout settings to;
    // without the flag, the last one listed is the most recently added.
    QJsonObject chosen = keyboards.last().toObject();
    for (const QJsonValue &value : keyboards) {
        const QJsonObject keyboard = value.toObject();
        if (keyboard.value("main").toBool()) {
            chosen = keyboard;
            break;
        }
    }
    KeyboardLayout layout;
    layout.rules = chosen.value("rules").toString();
    layout.model = chosen.value("model").toString();
    layout.layout = chosen.value("layout").toString();
    layout.variant = chosen.value("variant").toString();
    layout.options = chosen.value("options").toString();
    return layout;
}

// ---- Clipboard --------------------------------------------------------------

bool HyprlandDesktop::offersText(const QStringList &offeredTypes) {
    return offersAny(offeredTypes, plainTextTypes()) && !offersAny(offeredTypes, fileListTypes());
}

QString HyprlandDesktop::preferredBinaryType(const QStringList &offeredTypes) {
    if (offeredTypes.isEmpty() || offersText(offeredTypes))
        return {};
    // Copied files first: restored as a file list they paste as files again.
    if (offeredTypes.contains("text/uri-list"))
        return "text/uri-list";
    if (offeredTypes.contains("image/png"))
        return "image/png";
    for (const QString &type : offeredTypes)
        if (type.startsWith("image/"))
            return type;
    return offeredTypes.first();
}

Result<ClipboardText> HyprlandDesktop::clipboardText() {
    const ProcessResult reply = runTool(m_runner, m_tools.wlPaste, {"--no-newline", "--type", "text"});
    if (!reply.started || reply.timedOut)
        return readError("The clipboard could not be read.", m_tools.wlPaste, reply);
    // A non-zero exit is how wl-paste says there is no text ("Nothing is
    // copied", or only other types), whatever the words on stderr.
    if (reply.exitCode != 0)
        return ClipboardText{};
    return ClipboardText{true, reply.output};
}

Result<ClipboardText> HyprlandDesktop::primaryText() {
    const ProcessResult reply = runTool(m_runner, m_tools.wlPaste, {"--primary", "--no-newline", "--type", "text"});
    if (!reply.started || reply.timedOut)
        return readError("The primary selection could not be read.", m_tools.wlPaste, reply);
    if (reply.exitCode != 0)
        return ClipboardText{};
    return ClipboardText{true, reply.output};
}

Result<ClipboardContent> HyprlandDesktop::readClipboard() {
    const ProcessResult listing = runTool(m_runner, m_tools.wlPaste, {"--list-types"});
    if (!listing.started || listing.timedOut)
        return readError("The clipboard could not be read.", m_tools.wlPaste, listing);
    const QStringList types = typesFromListing(listing.output);
    if (listing.exitCode != 0 || types.isEmpty())
        return ClipboardContent{};

    ClipboardContent content;
    QStringList arguments;
    if (offersText(types)) {
        content.kind = ClipboardContent::Kind::Text;
        arguments = {"--no-newline", "--type", "text"};
    } else {
        // No --no-newline: binary data must come back byte for byte.
        content.kind = ClipboardContent::Kind::Other;
        content.mimeType = preferredBinaryType(types);
        arguments = {"--type", content.mimeType};
    }
    const ProcessResult reply = runTool(m_runner, m_tools.wlPaste, arguments);
    if (!reply.started || reply.timedOut)
        return readError("The clipboard could not be read.", m_tools.wlPaste, reply);
    // The owner went away between the two calls: there is nothing to keep.
    if (reply.exitCode != 0)
        return ClipboardContent{};
    content.data = reply.output;
    return content;
}

VoidResult HyprlandDesktop::writeClipboard(const ClipboardContent &content, ClipboardMark mark) {
    QStringList arguments;
    QByteArray input;
    const bool clears = content.kind == ClipboardContent::Kind::Empty
                        || (content.kind == ClipboardContent::Kind::Text && content.data.isEmpty());
    if (clears) {
        // Empty text pastes the same nothing as an empty clipboard, and
        // --clear leaves no process behind that owns an empty selection.
        arguments = {"--clear"};
    } else {
        const bool isText = content.kind == ClipboardContent::Kind::Text;
        const QString type = isText ? textMimeType : content.mimeType;
        if (type.isEmpty())
            return Error{ErrorCode::Clipboard, writeFailedMessage, "no type to write the content as"};
        arguments = {"--type", type};
        if (mark == ClipboardMark::Sensitive)
            arguments << "--sensitive";
        input = content.data;
    }
    // discardOutput: wl-copy leaves a child that owns the selection and would
    // otherwise hold our pipes open until the next copy.
    const ProcessResult reply = runTool(m_runner, m_tools.wlCopy, arguments, input, true);
    if (!reply.succeeded())
        return Error{ErrorCode::Clipboard, writeFailedMessage, clipboardFailure(m_tools.wlCopy, reply)};
    return success();
}

VoidResult HyprlandDesktop::setClipboardText(const QByteArray &utf8, ClipboardMark mark) {
    ClipboardContent content;
    content.kind = ClipboardContent::Kind::Text;
    content.data = utf8;
    return writeClipboard(content, mark);
}

} // namespace fixer
