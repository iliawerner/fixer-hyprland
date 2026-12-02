// The commands around a run: run, retry, cancel, last and history.

#include <QJsonArray>

#include <functional>

#include <unistd.h>

#include "cancel.h"
#include "cli_internal.h"
#include "lock.h"
#include "runner.h"
#include "textutil.h"

namespace fixer::cli {

namespace {

constexpr int defaultHistoryLimit = 20;
constexpr int shownIdChars = 8;
constexpr int maxDetailChars = 120;

QCommandLineOption quietOption() {
    return QCommandLineOption("quiet", "Show no notifications");
}

// The run's own notifier and the one for the one-time note about Google.
// With --quiet, or when no notification program exists, there is no second
// one: the runner then leaves the note for a run that can show it.
struct Notifiers {
    std::unique_ptr<Notifier> run;
    std::unique_ptr<Notifier> disclosure;
};

Notifiers makeNotifiers(ProcessRunner &runner, bool quiet) {
    Notifiers notifiers;
    if (quiet) {
        notifiers.run = std::make_unique<NullNotifier>();
        return notifiers;
    }
    notifiers.run = makeNotifier(runner);
    if (!dynamic_cast<NullNotifier *>(notifiers.run.get()))
        notifiers.disclosure = makeNotifier(runner);
    return notifiers;
}

// "Hyprland did not accept the key." with a detail becomes "Hyprland did not
// accept the key (key not found)." The detail is a tool's answer, kept to one
// bounded line.
QString withDetail(const QString &sentence, const QString &detail) {
    const QString cause = singleLine(detail, maxDetailChars);
    if (cause.isEmpty())
        return sentence;
    QString text = sentence;
    while (text.endsWith('.'))
        text.chop(1);
    return text + " (" + cause + ").";
}

QString copiedLine(const RunOutcome &outcome, const Messages &english) {
    QString line = "The result is on the clipboard.";
    const QString why = english.describe(outcome.reason);
    if (!why.isEmpty())
        line += ' ' + withDetail(why, outcome.detail);
    return line;
}

QString failureLine(const RunOutcome &outcome, const Messages &english) {
    if (outcome.error)
        return english.describe(*outcome.error);
    return "The run failed.";
}

// The outcome as the caller asked for it. A hotkey's stdout and stderr end in
// the compositor's log, so neither line ever holds the selection or the result.
int report(const RunOutcome &outcome, bool json, const Messages &english) {
    if (json) {
        print(outcome.toJson());
        return outcome.exitCode();
    }
    switch (outcome.kind) {
    case RunOutcome::Kind::PasteSent:
        print(stdout, "Paste sent.");
        break;
    case RunOutcome::Kind::Copied:
        print(stdout, copiedLine(outcome, english));
        break;
    case RunOutcome::Kind::NoSelection:
        print(stderr, "No text is selected.");
        break;
    case RunOutcome::Kind::Cancelled:
        print(stderr, "Cancelled.");
        break;
    case RunOutcome::Kind::HistoryOnly:
    case RunOutcome::Kind::Busy:
    case RunOutcome::Kind::Incomplete:
    case RunOutcome::Kind::Failed:
        print(stderr, failureLine(outcome, english));
        break;
    }
    return outcome.exitCode();
}

// A failure before the runner exists. A hotkey has no terminal, so the
// sentence is shown as a notification as well as printed (--quiet gives a
// notifier that shows nothing). Outside Hyprland nothing is shown, as in the
// runner's first step: there the command was typed, and stderr is read.
int failShown(Context &context, Notifier &notifier, const QString &problem) {
    const std::optional<Error> unavailable = context.desktop().unavailableReason();
    if (!unavailable || unavailable->code == ErrorCode::MissingTool) {
        notifier.show(context.notices().failed("Fixer", Error{ErrorCode::Usage, problem, {}}, {}));
        notifier.flush();
    }
    return fail(problem);
}

// What run and retry share: the wiring of the real implementations, the
// signals that cancel, and the report. `firstRun` creates the first action,
// which `run` does and `retry` does not need.
int runAndReport(const Command &command, bool firstRun, const std::function<RunOutcome(Runner &)> &body) {
    Context context;
    // The settings first: the desktop is built from them.
    const std::optional<QString> configProblem = context.loadConfig();
    Notifiers notifiers = makeNotifiers(context.runner(), command.isSet("quiet"));
    if (configProblem)
        return failShown(context, *notifiers.run, *configProblem);
    // Where Fixer cannot work it creates nothing, not even its first action:
    // the runner refuses in its first step and says why.
    if (firstRun && !context.desktop().unavailableReason()) {
        if (const std::optional<QString> problem = ensureFirstAction(context))
            return failShown(context, *notifiers.run, *problem);
    }

    // Installed before the runner exists, so a Ctrl+C or `fixer cancel` that
    // arrives early is not lost.
    CancelToken token;
    SignalCanceller canceller(&token);
    RunLock lock(context.paths());

    RunnerDeps deps;
    deps.desktop = &context.desktop();
    deps.model = &context.model();
    deps.secrets = &context.secrets();
    deps.actions = &context.actions();
    deps.history = &context.history();
    deps.notifier = notifiers.run.get();
    deps.disclosure = notifiers.disclosure.get();
    deps.lock = &lock;
    deps.clock = &context.clock();
    deps.cancel = &token;
    deps.messages = &context.notices();
    deps.config = context.config();
    deps.paths = context.paths();

    Runner runner(deps);
    const RunOutcome outcome = body(runner);
    return report(outcome, command.wantsJson(), context.english());
}

// cli.h: `last` and `history` first mark dead runs interrupted and delete
// expired entries, so what they list is true right now.
void bringHistoryUpToDate(Context &context) {
    const std::optional<RunInfo> live = runningRun(context.paths());
    if (!live)
        context.history().markInterrupted({});
    else if (!live->historyId.isEmpty())
        context.history().markInterrupted(live->historyId);
    // A live run without an id yet may be about to write its first entry;
    // marking anything now could mark that one, so nothing is marked.
    // Deleted only when the retention is known beyond doubt, see retentionIsKnown().
    if (retentionIsKnown(context.config(), context.paths().configFile, context.clock().now()))
        context.history().purgeExpired(context.config().retentionDays);
}

QString isoTime(const QDateTime &time) {
    return time.toUTC().toString(Qt::ISODateWithMs);
}

QJsonValue deliveryValue(const HistoryEntry &entry) {
    if (!entry.delivery)
        return QJsonValue(QJsonValue::Null);
    return deliveryOutcomeName(*entry.delivery);
}

QJsonObject lastJson(const HistoryEntry &entry) {
    QJsonObject object;
    object.insert("id", entry.id);
    object.insert("action", entry.action.name);
    object.insert("createdAt", isoTime(entry.createdAt));
    object.insert("status", entryStatusName(entry.status));
    object.insert("delivery", deliveryValue(entry));
    object.insert("result", entry.result);
    return object;
}

int copyLast(Context &context, const HistoryEntry &entry, bool json) {
    HyprlandDesktop &desktop = context.desktop();
    if (const std::optional<Error> reason = desktop.unavailableReason())
        return fail(reason->message);
    // Plain, not sensitive: the user asked for it, so a clipboard manager
    // may keep it like any other copy.
    const VoidResult copied = desktop.setClipboardText(entry.result.toUtf8(), ClipboardMark::Plain);
    if (!copied.ok())
        return fail(copied.error().message);
    if (json)
        print(lastJson(entry));
    else
        print(stdout, "Copied the last result to the clipboard.");
    return 0;
}

// The list of `fixer history --json`: what happened, never what was written.
QJsonObject historyEntryJson(const HistoryEntry &entry) {
    QJsonObject object;
    object.insert("id", entry.id);
    object.insert("createdAt", isoTime(entry.createdAt));
    object.insert("updatedAt", isoTime(entry.updatedAt));
    object.insert("action", entry.action.name);
    object.insert("status", entryStatusName(entry.status));
    object.insert("stage", entryStageName(entry.stage));
    object.insert("delivery", deliveryValue(entry));
    object.insert("errorMessage", textOrNull(entry.errorMessage));
    object.insert("sourceChars", codePointCount(entry.sourceText));
    object.insert("resultChars", codePointCount(entry.result));
    object.insert("retryOf", textOrNull(entry.retryOf));
    return object;
}

QStringList historyLines(const QList<HistoryEntry> &entries) {
    QList<QStringList> rows;
    for (const HistoryEntry &entry : entries) {
        rows << QStringList{
            entry.createdAt.toLocalTime().toString("yyyy-MM-dd HH:mm"),
            entryStatusName(entry.status),
            entry.delivery ? deliveryOutcomeName(*entry.delivery) : QString("-"),
            singleLine(entry.action.name, 80),
            entry.id.left(shownIdChars),
        };
    }
    return alignedRows(rows);
}

int listHistory(Context &context, const Command &command) {
    bool valid = false;
    const int limit = command.value("limit").toInt(&valid);
    if (!valid || limit < 1)
        return fail("--limit takes a whole number greater than 0.");

    const QList<HistoryEntry> entries = context.history().list(limit);
    if (command.wantsJson()) {
        QJsonArray list;
        for (const HistoryEntry &entry : entries)
            list.append(historyEntryJson(entry));
        print(QJsonObject{{"directory", context.history().directory()}, {"entries", list}});
        return 0;
    }
    if (entries.isEmpty()) {
        print(stderr, "There is no history yet.");
        return 0;
    }
    for (const QString &line : historyLines(entries))
        print(stdout, line);
    return 0;
}

int clearHistory(Context &context) {
    const Result<int> deleted = context.history().clearFinished();
    if (!deleted.ok())
        return fail(deleted.error().message);
    const int count = deleted.value();
    print(stdout, count == 1 ? QString("Deleted 1 entry.") : QString("Deleted %1 entries.").arg(count));
    return 0;
}

} // namespace

int run(const QStringList &arguments) {
    Command command("run", "Rewrite the selected text with an action and paste the result.");
    command.positional("action", "The action's file name, as fixer actions lists it.", "<action>");
    command.json();
    command.option(quietOption());
    command.process(arguments);

    const QString name = command.argument(1);
    if (name.isEmpty())
        return fail("Name an action: fixer run <action>. fixer actions lists them.");
    if (command.argumentCount() > 2)
        return fail("fixer run takes one action name.");
    return runAndReport(command, true, [&name](Runner &runner) { return runner.run(name); });
}

int retry(const QStringList &arguments) {
    Command command("retry",
                    "Run a stored operation again, the newest one without an id. The result goes to the clipboard "
                    "and is never pasted.");
    command.positional("id", "The history id, or its first characters, as fixer history lists it.", "[<id>]");
    command.json();
    command.option(quietOption());
    command.process(arguments);

    if (command.argumentCount() > 2)
        return fail("fixer retry takes at most one history id.");
    const QString id = command.argument(1);
    return runAndReport(command, false, [&id](Runner &runner) { return runner.retry(id); });
}

int cancel(const QStringList &arguments) {
    Command command("cancel", "Stop the action that is running.");
    command.process(arguments);
    if (command.argumentCount() > 1)
        return fail("fixer cancel takes no arguments.");

    Context context;
    const Result<bool> cancelled = cancelRunningRun(context.paths());
    if (!cancelled.ok())
        return fail(cancelled.error().message);
    if (!cancelled.value())
        return fail("Nothing is running.");
    print(stdout, "Cancelled the running action.");
    return 0;
}

int last(const QStringList &arguments) {
    Command command("last", "Print the result of the newest operation that has one.");
    command.option(QCommandLineOption("copy", "Put the result on the clipboard instead of printing it"));
    command.json();
    command.process(arguments);
    if (command.argumentCount() > 1)
        return fail("fixer last takes no arguments.");

    Context context;
    if (const std::optional<QString> problem = context.loadConfig())
        return fail(*problem);
    bringHistoryUpToDate(context);
    const std::optional<HistoryEntry> entry = context.history().latestWithResult();
    if (!entry)
        return fail("There is no result yet.");

    if (command.isSet("copy"))
        return copyLast(context, *entry, command.wantsJson());
    if (command.wantsJson())
        print(lastJson(*entry));
    else if (::isatty(STDOUT_FILENO))
        // A result is text a model wrote. On a terminal an escape sequence in
        // it could change what the terminal shows; a pipe or a file gets the
        // result byte for byte.
        print(stdout, withoutTerminalControls(entry->result));
    else
        print(stdout, entry->result);
    return 0;
}

int history(const QStringList &arguments) {
    Command command("history",
                    "List past operations, newest first, without their texts. fixer history clear deletes every "
                    "finished entry.");
    command.positional("clear", "Delete every finished entry.", "[clear]");
    command.json();
    command.option(QCommandLineOption("limit", "Show at most <n> entries (default 20)", "n",
                                      QString::number(defaultHistoryLimit)));
    command.process(arguments);

    const QString word = command.argument(1);
    if (!word.isEmpty() && word != "clear")
        return fail(QString("fixer history has no subcommand \"%1\". Use fixer history or fixer history clear.")
                        .arg(singleLine(word, 40)));
    if (command.argumentCount() > 2)
        return fail("fixer history clear takes no arguments.");

    Context context;
    if (const std::optional<QString> problem = context.loadConfig())
        return fail(*problem);
    bringHistoryUpToDate(context);
    return word == "clear" ? clearHistory(context) : listHistory(context, command);
}

} // namespace fixer::cli
