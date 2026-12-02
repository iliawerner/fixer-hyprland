// The commands about action files: actions and its subcommands, and binds.

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QProcessEnvironment>

#include <unistd.h>

#include "binds.h"
#include "cli_internal.h"
#include "macimport.h"
#include "starters.h"
#include "textutil.h"

namespace fixer::cli {

namespace {

const QString templatePrompt = "Fix grammar and phrasing: {text}";
constexpr int maxShownWordChars = 60;

QString actionsUsage() {
    return "fixer actions, fixer actions new <name>, fixer actions import <file>, fixer actions export [<file>] "
           "and fixer actions starter";
}

void printProblems(const QList<ActionProblem> &problems) {
    for (const ActionProblem &problem : problems)
        print(stderr, problemLine(problem));
}

QJsonArray toArray(const QStringList &list) {
    return QJsonArray::fromStringList(list);
}

// ---- actions ----------------------------------------------------------------

QJsonObject actionJson(const Action &action) {
    QJsonObject object;
    object.insert("file", action.file);
    object.insert("name", action.name);
    object.insert("output", outputModeFileName(action.output));
    object.insert("model", textOrNull(action.model));
    object.insert("enabled", action.enabled);
    object.insert("usesSelection", action.usesSelection());
    return object;
}

QJsonObject listingJson(const QString &directory, const ActionStore::Listing &listing) {
    QJsonArray actions;
    for (const Action &action : listing.actions)
        actions.append(actionJson(action));
    QJsonArray problems;
    for (const ActionProblem &problem : listing.problems)
        problems.append(QJsonObject{{"file", problem.file}, {"line", problem.line}, {"message", problem.message}});
    return QJsonObject{{"directory", directory}, {"actions", actions}, {"problems", problems}};
}

QStringList listingLines(const QList<Action> &actions) {
    QList<QStringList> rows;
    for (const Action &action : actions) {
        rows << QStringList{
            action.file,
            action.enabled ? QString("on") : QString("off"),
            outputModeFileName(action.output),
            action.model.isEmpty() ? QString("default") : action.model,
            singleLine(action.name, maxShownWordChars),
        };
    }
    return alignedRows(rows);
}

int listActions(const QStringList &arguments) {
    Command command("actions",
                    "List the actions. Subcommands: new <name>, import <file>, export [<file>], starter; fixer "
                    "actions <subcommand> --help shows the options of each.");
    command.json();
    command.process(arguments);

    Context context;
    if (const std::optional<QString> problem = ensureFirstAction(context))
        return fail(*problem);
    const ActionStore &store = context.actions();
    const ActionStore::Listing listing = store.list();
    if (command.wantsJson()) {
        print(listingJson(store.directory(), listing));
        return 0;
    }
    for (const QString &line : listingLines(listing.actions))
        print(stdout, line);
    // A broken file is reported, but it does not make the listing a failure:
    // the other actions still work.
    printProblems(listing.problems);
    if (listing.actions.isEmpty() && listing.problems.isEmpty())
        print(stderr, QString("There are no actions in %1.").arg(store.directory()));
    return 0;
}

// ---- actions new ------------------------------------------------------------

QString invalidNameMessage(const QString &name) {
    const QString shown = singleLine(name, maxShownWordChars);
    const QString suggestion = slugify(name);
    if (isValidActionName(suggestion))
        return QString("\"%1\" cannot be an action name: use Latin letters, digits and dashes, for example %2.")
            .arg(shown, suggestion);
    return QString("\"%1\" cannot be an action name: use Latin letters, digits and dashes.").arg(shown);
}

Action templateAction(const QString &name) {
    Action action;
    action.file = name;
    action.name = name;
    action.output = OutputMode::Replace;
    action.enabled = true;
    action.prompt = templatePrompt;
    return action;
}

// The editor the user chose, as program and arguments, or nothing.
QStringList editorCommand() {
    const QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    QString editor = environment.value("VISUAL").trimmed();
    if (editor.isEmpty())
        editor = environment.value("EDITOR").trimmed();
    return editor.split(' ', Qt::SkipEmptyParts);
}

// Opens the new file in the user's editor when a person is at a terminal;
// a script gets the path and nothing else. Afterwards the file is read once,
// so a mistake made in the editor is reported at once.
int editAction(Context &context, const QString &name) {
    QStringList editor = editorCommand();
    if (editor.isEmpty() || !::isatty(STDIN_FILENO) || !::isatty(STDOUT_FILENO))
        return 0;
    const QString program = editor.takeFirst();
    const int exitCode = context.runner().runAttached(program, editor << context.actions().pathFor(name));
    if (exitCode < 0)
        return fail(QString("The editor %1 could not be run.").arg(singleLine(program, maxShownWordChars)));
    const Result<Action> edited = context.actions().load(name);
    if (!edited.ok())
        return fail(edited.error().message);
    return 0;
}

int newAction(const QStringList &arguments) {
    Command command("actions", "Create an action file from a template and open it in $VISUAL or $EDITOR.");
    command.positional("new", "The subcommand.", "new");
    command.positional("name", "The file name: Latin letters, digits and dashes.", "<name>");
    command.process(arguments);

    const QString name = command.argument(2);
    if (name.isEmpty())
        return fail("Name the new action: fixer actions new <name>.");
    if (command.argumentCount() > 3)
        return fail("fixer actions new takes one name.");

    Context context;
    if (const std::optional<QString> problem = ensureFirstAction(context))
        return fail(*problem);
    if (!isValidActionName(name))
        return fail(invalidNameMessage(name));
    const VoidResult saved = context.actions().save(templateAction(name), false);
    if (!saved.ok())
        return fail(saved.error().message);
    print(stdout, context.actions().pathFor(name));
    return editAction(context, name);
}

// ---- actions import ---------------------------------------------------------

std::optional<QByteArray> readInput(const QString &path) {
    QFile file;
    bool opened = false;
    if (path == "-") {
        opened = file.open(stdin, QIODevice::ReadOnly);
    } else {
        file.setFileName(path);
        opened = file.open(QIODevice::ReadOnly);
    }
    if (!opened)
        return std::nullopt;
    return file.readAll();
}

QJsonObject reportJson(const ImportReport &report) {
    return QJsonObject{
        {"created", toArray(report.created)},
        {"updated", toArray(report.updated)},
        {"unchanged", toArray(report.unchanged)},
        {"skippedDictation", toArray(report.skippedDictation)},
        {"disabledVoice", toArray(report.disabledVoice)},
        {"withoutText", toArray(report.withoutText)},
        {"problems", toArray(report.problems)},
    };
}

QStringList reportLines(const ImportReport &report) {
    const QList<QPair<QString, QStringList>> groups{
        {"Created", report.created},
        {"Updated", report.updated},
        {"Left alone (same id)", report.unchanged},
        {"Skipped Dictation", report.skippedDictation},
        {"Switched off because of {voice}", report.disabledVoice},
        {"Behave differently here (no {text})", report.withoutText},
    };
    QStringList lines;
    for (const auto &[label, names] : groups) {
        if (!names.isEmpty())
            lines << label + ": " + names.join(", ");
    }
    // Problems are sentences already, so they are joined with a space.
    if (!report.problems.isEmpty())
        lines << "Problems: " + report.problems.join(' ');
    return lines;
}

int importActions(const QStringList &arguments) {
    Command command("actions",
                    "Import the actions of the Mac version from its JSON (the savedActions array). An action whose "
                    "id already exists is left alone unless --update is given.");
    command.positional("import", "The subcommand.", "import");
    command.positional("file", "The JSON file, or - for standard input.", "<file>");
    command.option(QCommandLineOption("update", "Replace actions that have the same id"));
    command.json();
    command.process(arguments);

    const QString path = command.argument(2);
    if (path.isEmpty())
        return fail("Name the file to import: fixer actions import <file>, or - for standard input.");
    if (command.argumentCount() > 3)
        return fail("fixer actions import takes one file.");

    // No first action here: an import into an empty folder is the user's own
    // first content, and a starter created now would take the file name of
    // their "Fix grammar".
    Context context;
    const std::optional<QByteArray> json = readInput(path);
    if (!json)
        return fail(QString("The file %1 could not be read.").arg(singleLine(path, maxShownWordChars)));
    const Result<ImportReport> imported = importMacActions(*json, context.actions(), command.isSet("update"));
    if (!imported.ok())
        return fail(imported.error().message);

    if (command.wantsJson()) {
        print(reportJson(imported.value()));
        return 0;
    }
    const QStringList lines = reportLines(imported.value());
    if (lines.isEmpty())
        print(stderr, "The file holds no actions.");
    for (const QString &line : lines)
        print(stdout, line);
    return 0;
}

// ---- actions export ---------------------------------------------------------

int exportActions(const QStringList &arguments) {
    Command command("actions",
                    "Export every action as the JSON the Mac version stores, to standard output or to a file.");
    command.positional("export", "The subcommand.", "export");
    command.positional("file", "The file to write; standard output without one.", "[<file>]");
    command.option(QCommandLineOption("force", "Replace the file when it exists"));
    command.process(arguments);

    if (command.argumentCount() > 3)
        return fail("fixer actions export takes at most one file.");
    const QString path = command.argument(2);

    Context context;
    if (const std::optional<QString> problem = ensureFirstAction(context))
        return fail(*problem);
    const ActionStore::Listing listing = context.actions().list();
    printProblems(listing.problems);
    const QByteArray json = exportMacActions(listing.actions);

    if (path.isEmpty() || path == "-") {
        fwrite(json.constData(), 1, size_t(json.size()), stdout);
        fflush(stdout);
        return 0;
    }
    if (QFileInfo::exists(path) && !command.isSet("force"))
        return fail(QString("%1 already exists. Add --force to replace it.").arg(singleLine(path, maxShownWordChars)));
    const VoidResult written = writeFileAtomically(path, json, false);
    if (!written.ok())
        return fail(written.error().message);
    print(stdout, QString("Exported %1 actions to %2.").arg(listing.actions.size()).arg(path));
    return 0;
}

// ---- actions starter --------------------------------------------------------

int addStarters(const QStringList &arguments) {
    Command command("actions", "Add the starter actions of the Mac version that are not there yet.");
    command.positional("starter", "The subcommand.", "starter");
    command.json();
    command.process(arguments);
    if (command.argumentCount() > 2)
        return fail("fixer actions starter takes no arguments.");

    Context context;
    if (const std::optional<QString> problem = ensureFirstAction(context))
        return fail(*problem);
    const ActionStore &store = context.actions();
    QStringList added;
    QStringList existing;
    for (const Action &starter : starterActions()) {
        // A file of that name is the user's, edited or not: never replaced.
        if (QFileInfo::exists(store.pathFor(starter.file))) {
            existing << starter.file;
            continue;
        }
        const VoidResult saved = store.save(starter, false);
        if (!saved.ok())
            return fail(saved.error().message);
        added << starter.file;
    }

    if (command.wantsJson()) {
        print(QJsonObject{{"added", toArray(added)}, {"existing", toArray(existing)}});
        return 0;
    }
    if (!added.isEmpty())
        print(stdout, "Added: " + added.join(", "));
    if (!existing.isEmpty())
        print(stdout, "Already there: " + existing.join(", "));
    return 0;
}

} // namespace

int actions(const QStringList &arguments) {
    const QString word = subcommandWord(arguments);
    if (word.isEmpty())
        return listActions(arguments);
    if (word == "new")
        return newAction(arguments);
    if (word == "import")
        return importActions(arguments);
    if (word == "export")
        return exportActions(arguments);
    if (word == "starter")
        return addStarters(arguments);
    return fail(QString("fixer actions has no subcommand \"%1\". The forms are %2.")
                    .arg(singleLine(word, maxShownWordChars), actionsUsage()));
}

int binds(const QStringList &arguments) {
    Command command("binds",
                    "Print ready-to-paste hotkey lines for every enabled action and for fixer cancel. Fixer never "
                    "edits the Hyprland configuration itself.");
    command.json();
    command.process(arguments);
    if (command.argumentCount() > 1)
        return fail("fixer binds takes no arguments.");

    Context context;
    if (const std::optional<QString> problem = ensureFirstAction(context))
        return fail(*problem);
    const ActionStore::Listing listing = context.actions().list();
    const BindStyle style = detectBindStyle();
    const QStringList lines = bindLines(listing.actions, style);

    if (command.wantsJson()) {
        const QString styleName = style == BindStyle::Omarchy ? "omarchy" : "hyprland";
        print(QJsonObject{{"style", styleName}, {"lines", toArray(lines)}});
        return 0;
    }
    for (const QString &line : bindInstructions(style) + lines)
        print(stdout, line);
    printProblems(listing.problems);
    return 0;
}

} // namespace fixer::cli
