#pragma once

// The pieces the cli_*.cpp files share. Private to the command line: nothing
// outside cli*.cpp includes this header.

#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QStringList>

#include <cstdio>
#include <memory>
#include <optional>

#include "actions.h"
#include "clock.h"
#include "config.h"
#include "gemini.h"
#include "history.h"
#include "http.h"
#include "hyprland.h"
#include "localizer.h"
#include "messages.h"
#include "notify.h"
#include "paths.h"
#include "process.h"
#include "secrets.h"

namespace fixer::cli {

// ---- Output -----------------------------------------------------------------

// One line on `stream`, UTF-8, followed by a line break.
void print(FILE *stream, const QString &line);
// The object as indented JSON on stdout, which ends with a line break.
void print(const QJsonObject &object);
// The error sentence on stderr; returns the exit code 1. A failure stays
// plain text on stderr even with --json, so a script reads one sentence.
int fail(const QString &message);

// A JSON string, or null for an empty one.
QJsonValue textOrNull(const QString &text);

// Columns separated by two spaces, each padded to the widest cell of its
// column; the last column is never padded, so no line ends in spaces.
QStringList alignedRows(const QList<QStringList> &rows);

// ---- Command ----------------------------------------------------------------

// One command's parser, in the shape of Omarchy's own apps: the command word
// is positional 0, so `argument(1)` is the first word after it.
class Command {
public:
    Command(const QString &word, const QString &description);

    // Declares a positional argument for the help text only; the parser keeps
    // every positional word whatever is declared.
    void positional(const QString &name, const QString &description, const QString &syntax);
    void option(const QCommandLineOption &option);
    // {"json", "Print the result as JSON"}
    void json();

    // Exits by itself for --help or an unknown option, so a command takes no
    // lock and starts nothing before it.
    void process(const QStringList &arguments);

    bool isSet(const QString &name) const;
    QString value(const QString &name) const;
    bool wantsJson() const;
    QString argument(int index) const;
    qsizetype argumentCount() const;

private:
    QCommandLineParser m_parser;
    bool m_json = false;
};

// The first word after the command word that is not an option, skipping the
// values of `valueOptions` (given as "--limit"). Empty when there is none.
// Used to pick a subcommand before its own parser runs.
QString subcommandWord(const QStringList &arguments, const QStringList &valueOptions = {});

// ---- Wiring -----------------------------------------------------------------

// The real implementations, each built the first time a command asks for it,
// so `fixer cancel` never reads config.json and `fixer actions` never
// constructs a desktop. Not copyable: the parts refer to each other.
class Context {
public:
    Context();
    Context(const Context &) = delete;
    Context &operator=(const Context &) = delete;
    ~Context();

    // Reads config.json. The error message when it cannot be used; the
    // defaults stay in place then, which only `fixer doctor` relies on.
    std::optional<QString> loadConfig();

    const Paths &paths() const { return m_paths; }
    const Config &config() const { return m_config; }
    Clock &clock() { return m_clock; }
    ProcessRunner &runner() { return m_runner; }

    HyprlandDesktop &desktop();
    ModelClient &model();
    SecretStore &secrets();
    ActionStore &actions();
    HistoryStore &history();
    // The run's notifications, in the user's language.
    const Messages &notices();
    // The same wording in English, for command output, which is never translated.
    const Messages &english();
    // Whether this copy of Fixer has its window program, so a notification
    // may offer to open it.
    bool hasWindow() const;

private:
    Paths m_paths;
    Config m_config;
    SystemClock m_clock;
    SystemProcessRunner m_runner;
    std::unique_ptr<HyprlandDesktop> m_desktop;
    std::unique_ptr<QtHttpTransport> m_transport;
    std::unique_ptr<GeminiClient> m_model;
    std::unique_ptr<KeyringSecretStore> m_secrets;
    std::unique_ptr<ActionStore> m_actions;
    std::unique_ptr<HistoryStore> m_history;
    std::unique_ptr<Messages> m_notices;
    std::unique_ptr<Messages> m_english;
};

// ActionStore::ensureFirstRun() for the commands cli.h lists. The error
// message when the first action could not be created.
std::optional<QString> ensureFirstAction(Context &context);

// "<file>, line <n>: <message>", or "<file>: <message>" for a problem that is
// not about one line.
QString problemLine(const ActionProblem &problem);

// ---- Commands ---------------------------------------------------------------
// One function per command; each receives the whole argument list, program
// name first, and returns the exit code.

int run(const QStringList &arguments);
int retry(const QStringList &arguments);
int cancel(const QStringList &arguments);
int last(const QStringList &arguments);
int history(const QStringList &arguments);
int actions(const QStringList &arguments);
int key(const QStringList &arguments);
int binds(const QStringList &arguments);
int doctor(const QStringList &arguments);
int config(const QStringList &arguments);
int open(const QStringList &arguments);

} // namespace fixer::cli
