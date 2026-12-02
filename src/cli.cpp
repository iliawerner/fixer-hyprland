#include "cli.h"

#include <QJsonDocument>

#include <algorithm>
#include <iterator>

#include <QCoreApplication>

#include "cli_internal.h"
#include "open.h"
#include "textutil.h"

namespace fixer {

namespace cli {

// ---- Output -----------------------------------------------------------------

void print(FILE *stream, const QString &line) {
    // fwrite rather than fputs: a result may legitimately hold a NUL byte,
    // and it must come out whole.
    const QByteArray bytes = line.toUtf8() + '\n';
    fwrite(bytes.constData(), 1, size_t(bytes.size()), stream);
    fflush(stream);
}

void print(const QJsonObject &object) {
    const QByteArray bytes = QJsonDocument(object).toJson(QJsonDocument::Indented);
    fwrite(bytes.constData(), 1, size_t(bytes.size()), stdout);
    fflush(stdout);
}

int fail(const QString &message) {
    print(stderr, message);
    return 1;
}

QJsonValue textOrNull(const QString &text) {
    return text.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(text);
}

QStringList alignedRows(const QList<QStringList> &rows) {
    QList<qsizetype> widths;
    for (const QStringList &row : rows) {
        for (qsizetype column = 0; column < row.size(); ++column) {
            if (widths.size() <= column)
                widths << 0;
            widths[column] = std::max(widths[column], row[column].size());
        }
    }
    QStringList lines;
    for (const QStringList &row : rows) {
        QString line;
        for (qsizetype column = 0; column < row.size(); ++column) {
            const bool lastColumn = column == row.size() - 1;
            line += lastColumn ? row[column] : row[column].leftJustified(widths[column]) + "  ";
        }
        lines << line;
    }
    return lines;
}

// ---- Command ----------------------------------------------------------------

Command::Command(const QString &word, const QString &description) {
    m_parser.setApplicationDescription(description);
    m_parser.addHelpOption();
    m_parser.addPositionalArgument(word, "The command.", word);
}

void Command::positional(const QString &name, const QString &description, const QString &syntax) {
    m_parser.addPositionalArgument(name, description, syntax);
}

void Command::option(const QCommandLineOption &option) {
    m_parser.addOption(option);
}

void Command::json() {
    m_parser.addOption(QCommandLineOption("json", "Print the result as JSON"));
    m_json = true;
}

void Command::process(const QStringList &arguments) {
    m_parser.process(arguments);
}

bool Command::isSet(const QString &name) const {
    return m_parser.isSet(name);
}

QString Command::value(const QString &name) const {
    return m_parser.value(name);
}

bool Command::wantsJson() const {
    return m_json && m_parser.isSet("json");
}

QString Command::argument(int index) const {
    return m_parser.positionalArguments().value(index);
}

qsizetype Command::argumentCount() const {
    return m_parser.positionalArguments().size();
}

QString subcommandWord(const QStringList &arguments, const QStringList &valueOptions) {
    // Index 0 is the program, 1 the command word.
    for (qsizetype index = 2; index < arguments.size(); ++index) {
        const QString &argument = arguments[index];
        if (argument == "--")
            return arguments.value(index + 1);
        if (valueOptions.contains(argument)) {
            ++index;
            continue;
        }
        // A lone dash is a word (standard input), not an option.
        if (!argument.startsWith('-') || argument == "-")
            return argument;
    }
    return {};
}

// ---- Wiring -----------------------------------------------------------------

Context::Context() : m_paths(Paths::fromEnvironment()) {}

Context::~Context() = default;

std::optional<QString> Context::loadConfig() {
    Result<Config> loaded = Config::load(m_paths.configFile);
    if (!loaded.ok())
        return loaded.error().message;
    m_config = loaded.take();
    return std::nullopt;
}

HyprlandDesktop &Context::desktop() {
    if (!m_desktop)
        m_desktop = std::make_unique<HyprlandDesktop>(m_runner, m_config);
    return *m_desktop;
}

ModelClient &Context::model() {
    if (!m_model) {
        m_transport = std::make_unique<QtHttpTransport>();
        m_model = std::make_unique<GeminiClient>(*m_transport, GeminiClient::baseUrlFromEnvironment());
    }
    return *m_model;
}

SecretStore &Context::secrets() {
    if (!m_secrets)
        m_secrets = std::make_unique<KeyringSecretStore>(m_runner);
    return *m_secrets;
}

ActionStore &Context::actions() {
    if (!m_actions)
        m_actions = std::make_unique<ActionStore>(m_paths.actionsDir);
    return *m_actions;
}

HistoryStore &Context::history() {
    if (!m_history)
        m_history = std::make_unique<HistoryStore>(m_paths.historyDir, m_clock);
    return *m_history;
}

const Messages &Context::notices() {
    if (!m_notices)
        m_notices = std::make_unique<Messages>(Localizer(), hasWindow(), "fixer");
    return *m_notices;
}

const Messages &Context::english() {
    if (!m_english)
        m_english = std::make_unique<Messages>(Localizer("en"), false, "fixer");
    return *m_english;
}

bool Context::hasWindow() const {
    return !findWindowProgram(QCoreApplication::applicationDirPath()).isEmpty();
}

std::optional<QString> ensureFirstAction(Context &context) {
    const Result<bool> created = context.actions().ensureFirstRun();
    if (!created.ok())
        return created.error().message;
    return std::nullopt;
}

QString problemLine(const ActionProblem &problem) {
    // One arg() call with every value, so a "%2" inside a file name is not
    // replaced again by a later call.
    // A file's name is whatever the folder holds: shown bounded and on one line.
    const QString file = singleLine(problem.file, 80);
    if (problem.line > 0)
        return QString("%1, line %2: %3").arg(file, QString::number(problem.line), problem.message);
    return QString("%1: %2").arg(file, problem.message);
}

} // namespace cli

namespace {

struct CommandEntry {
    const char *word;
    const char *syntax;
    const char *description;
    int (*handler)(const QStringList &arguments);
    bool window = false;   // the one command that needs a display
};

// The commands in the order `fixer help` lists them. Plain C strings, so
// isCliCommand() works before any Qt object exists.
constexpr CommandEntry commands[] = {
    {"open", "open", "Open the window: past operations, their results, the Gemini key", cli::open, true},
    {"run", "run <action>", "Rewrite the selected text with an action and paste the result", cli::run},
    {"retry", "retry [<id>]", "Run a stored operation again; the result goes to the clipboard", cli::retry},
    {"cancel", "cancel", "Stop the action that is running", cli::cancel},
    {"last", "last", "Print the last result (--copy puts it on the clipboard)", cli::last},
    {"history", "history", "List past operations (history clear deletes the finished ones)", cli::history},
    {"actions", "actions", "List the actions (actions new, import, export, starter)", cli::actions},
    {"key", "key set|check|clear", "Store, test or remove the Gemini API key", cli::key},
    {"binds", "binds", "Print hotkey lines for the Hyprland configuration", cli::binds},
    {"doctor", "doctor", "Check that everything Fixer needs is in place", cli::doctor},
    {"config", "config", "Show every file and setting (config init writes commented settings files)", cli::config},
    {"help", "help [<command>]", "List the commands, or show the options of one", nullptr},
};

const CommandEntry *findCommand(const QString &word) {
    const auto found = std::find_if(std::begin(commands), std::end(commands),
                                    [&word](const CommandEntry &entry) { return word == QLatin1String(entry.word); });
    return found == std::end(commands) ? nullptr : found;
}

void printUsage() {
    cli::print(stdout, "Usage: fixer <command> [options]");
    cli::print(stdout, QString());
    // cliSummary() ends with a line break of its own.
    const QByteArray summary = cliSummary().toUtf8();
    fwrite(summary.constData(), 1, size_t(summary.size()), stdout);
    fflush(stdout);
}

} // namespace

bool isCliCommand(const QString &word) {
    return findCommand(word) != nullptr;
}

QString cliSummary() {
    qsizetype width = 0;
    for (const CommandEntry &entry : commands)
        width = std::max(width, qsizetype(qstrlen(entry.syntax)));
    const auto line = [width](const CommandEntry &entry) {
        return "  " + QString::fromLatin1(entry.syntax).leftJustified(width) + "  "
               + QString::fromUtf8(entry.description) + "\n";
    };

    QString text = "Window:\n";
    for (const CommandEntry &entry : commands)
        if (entry.window)
            text += line(entry);
    text += "\nCommands that need no display (fixer help <command> for options):\n";
    for (const CommandEntry &entry : commands)
        if (!entry.window)
            text += line(entry);
    return text;
}

int runCli(const QStringList &arguments) {
    const QString word = arguments.value(1);
    if (word == "help") {
        // "fixer help run" is "fixer run --help": each command's own parser
        // knows its options best.
        const CommandEntry *topic = findCommand(arguments.value(2));
        if (topic && topic->handler)
            return runCli({arguments.value(0), QString::fromLatin1(topic->word), "--help"});
        printUsage();
        return 0;
    }
    const CommandEntry *command = findCommand(word);
    if (command && command->handler)
        return command->handler(arguments);
    printUsage();
    return 0;
}

} // namespace fixer
