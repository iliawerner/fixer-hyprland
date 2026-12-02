// The commands that set Fixer up: key and doctor.

#include <QFile>
#include <QProcessEnvironment>

#include <csignal>
#include <cstdlib>
#include <cstring>
#include <iterator>

#include <termios.h>
#include <unistd.h>

#include "cancel.h"
#include "cli_internal.h"
#include "doctor.h"
#include "textutil.h"

namespace fixer::cli {

namespace {

const QString keyUsage = "Use fixer key set, fixer key check or fixer key clear.";

// ---- Reading the key without echo -------------------------------------------

// Everything the signal handler touches is static: a handler has no object.
struct termios savedTerminal {};
volatile std::sig_atomic_t terminalChanged = 0;
constexpr int restoredSignals[] = {SIGINT, SIGTERM, SIGHUP, SIGQUIT};
struct sigaction previousActions[std::size(restoredSignals)];
struct sigaction previousSuspend {};

// A Ctrl+C at the prompt must not leave the terminal without echo. Only
// async-signal-safe calls: put the terminal back, end the prompt's line, then
// die of the same signal as if no handler had been installed.
void restoreAndDie(int signalNumber) {
    if (terminalChanged)
        ::tcsetattr(STDIN_FILENO, TCSANOW, &savedTerminal);
    const char newline = '\n';
    const ssize_t written = ::write(STDERR_FILENO, &newline, 1);
    static_cast<void>(written);
    ::signal(signalNumber, SIG_DFL);
    ::raise(signalNumber);
}

// Echo is off for the lifetime of this object, and back on afterwards on
// every path, a signal included.
class HiddenInput {
public:
    HiddenInput() {
        if (::tcgetattr(STDIN_FILENO, &savedTerminal) != 0)
            return;
        struct sigaction action {};
        action.sa_handler = restoreAndDie;
        sigemptyset(&action.sa_mask);
        for (size_t index = 0; index < std::size(restoredSignals); ++index)
            ::sigaction(restoredSignals[index], &action, &previousActions[index]);
        // Ctrl+Z would stop the process with the echo still off and hand the
        // shell a terminal that shows nothing typed. For the few seconds of
        // the prompt it cannot be suspended.
        struct sigaction ignore {};
        ignore.sa_handler = SIG_IGN;
        sigemptyset(&ignore.sa_mask);
        ::sigaction(SIGTSTP, &ignore, &previousSuspend);
        struct termios quiet = savedTerminal;
        quiet.c_lflag &= ~tcflag_t(ECHO);
        terminalChanged = 1;
        ::tcsetattr(STDIN_FILENO, TCSAFLUSH, &quiet);
    }
    ~HiddenInput() {
        if (!terminalChanged)
            return;
        ::tcsetattr(STDIN_FILENO, TCSANOW, &savedTerminal);
        terminalChanged = 0;
        for (size_t index = 0; index < std::size(restoredSignals); ++index)
            ::sigaction(restoredSignals[index], &previousActions[index], nullptr);
        ::sigaction(SIGTSTP, &previousSuspend, nullptr);
    }
    HiddenInput(const HiddenInput &) = delete;
    HiddenInput &operator=(const HiddenInput &) = delete;
};

// One line typed at the terminal, without echo. The C buffer is wiped before
// it is freed, so the key does not linger in freed memory.
QString promptForKey() {
    fputs("Gemini API key: ", stderr);
    fflush(stderr);
    char *buffer = nullptr;
    size_t capacity = 0;
    ssize_t length = -1;
    {
        const HiddenInput hidden;
        length = ::getline(&buffer, &capacity, stdin);
    }
    // The Enter key was not echoed either, so the next output would follow
    // the prompt on the same line.
    fputs("\n", stderr);
    const QString key = length > 0 ? QString::fromUtf8(buffer, length).trimmed() : QString();
    if (buffer) {
        ::explicit_bzero(buffer, capacity);
        std::free(buffer);
    }
    return key;
}

QString keyFromPipe() {
    QFile input;
    if (!input.open(stdin, QIODevice::ReadOnly))
        return {};
    QByteArray bytes = input.readAll();
    const QString key = QString::fromUtf8(bytes).trimmed();
    bytes.fill('\0');
    return key;
}

// ---- key subcommands --------------------------------------------------------

int setKey(const QStringList &arguments) {
    Command command("key",
                    "Store the Gemini API key in the keyring. The key is read from standard input, or typed at a "
                    "prompt without echo; never from the command line.");
    command.positional("set", "The subcommand.", "set");
    command.process(arguments);
    // Not even repeated in the message: an argument that was meant as the key
    // is already visible to every process of the user.
    if (command.argumentCount() > 2)
        return fail("The key is read from standard input, never from the command line.");

    const QString key = ::isatty(STDIN_FILENO) ? promptForKey() : keyFromPipe();
    if (key.isEmpty())
        return fail("No key was given.");
    Context context;
    const VoidResult stored = context.secrets().store(key);
    if (!stored.ok())
        return fail(stored.error().message);
    print(stdout, "Stored the Gemini key in the keyring.");
    if (!QProcessEnvironment::systemEnvironment().value("GEMINI_API_KEY").isEmpty())
        print(stderr, "GEMINI_API_KEY is set in this environment and is used instead of the keyring.");
    return 0;
}

int checkKey(const QStringList &arguments) {
    Command command("key", "Check that the Gemini API key works by listing the models it may use.");
    command.positional("check", "The subcommand.", "check");
    command.json();
    command.process(arguments);
    if (command.argumentCount() > 2)
        return fail("fixer key check takes no arguments.");

    Context context;
    const SecretLookup found = context.secrets().lookup();
    if (found.error)
        return fail(found.error->message);
    if (found.source == SecretLookup::Source::None)
        return fail("No Gemini API key is set. Run fixer key set.");

    CancelToken token;
    SignalCanceller canceller(&token);
    const Result<QStringList> models = context.model().listModels(found.key, &token);
    if (!models.ok())
        return fail(models.error().message);

    const bool fromEnvironment = found.source == SecretLookup::Source::Environment;
    const qsizetype count = models.value().size();
    if (command.wantsJson()) {
        print(QJsonObject{{"ok", true},
                          {"source", fromEnvironment ? "environment" : "keyring"},
                          {"models", qint64(count)}});
        return 0;
    }
    print(stdout, QString("The key works: %1 models are available (key from %2).")
                      .arg(count)
                      .arg(fromEnvironment ? "GEMINI_API_KEY" : "the keyring"));
    return 0;
}

int clearKey(const QStringList &arguments) {
    Command command("key", "Remove the Gemini API key from the keyring.");
    command.positional("clear", "The subcommand.", "clear");
    command.process(arguments);
    if (command.argumentCount() > 2)
        return fail("fixer key clear takes no arguments.");

    Context context;
    const VoidResult cleared = context.secrets().clear();
    if (!cleared.ok())
        return fail(cleared.error().message);
    print(stdout, "Removed the Gemini key from the keyring.");
    return 0;
}

// Bare `fixer key`: its help for --help, otherwise the forms there are.
int keyHelp(const QStringList &arguments) {
    Command command("key", "Store, check or remove the Gemini API key.");
    command.positional("subcommand", "set, check or clear.", "set|check|clear");
    command.process(arguments);
    return fail(keyUsage);
}

} // namespace

int key(const QStringList &arguments) {
    const QString word = subcommandWord(arguments);
    if (word.isEmpty())
        return keyHelp(arguments);
    if (word == "set")
        return setKey(arguments);
    if (word == "check")
        return checkKey(arguments);
    if (word == "clear")
        return clearKey(arguments);
    return fail(QString("fixer key has no subcommand \"%1\". %2").arg(singleLine(word, 40), keyUsage));
}

int doctor(const QStringList &arguments) {
    Command command("doctor",
                    "Check everything Fixer needs, read-only: the desktop, the keyring and key, the settings, the "
                    "actions and notifications.");
    command.json();
    command.process(arguments);
    if (command.argumentCount() > 1)
        return fail("fixer doctor takes no arguments.");

    Context context;
    // A broken config.json is one of the doctor's own findings, so it is not
    // a reason to stop: the desktop is checked with the defaults instead.
    static_cast<void>(context.loadConfig());

    DoctorDeps deps;
    deps.desktop = &context.desktop();
    deps.secrets = &context.secrets();
    deps.paths = context.paths();
    deps.hasWindow = context.hasWindow();
    const DoctorReport report = runDoctor(deps);
    if (command.wantsJson())
        print(report.toJson());
    else
        for (const QString &line : report.lines())
            print(stdout, line);
    return report.ok() ? 0 : 1;
}

} // namespace fixer::cli
