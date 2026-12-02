// The commands about Fixer's own files and its window: config and open.

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>

#include <cerrno>
#include <cstring>
#include <vector>

#include <unistd.h>

#include "cli_internal.h"
#include "open.h"
#include "textutil.h"
#include "windowconfig.h"

namespace fixer::cli {

namespace {

const QString configUsage = "Use fixer config or fixer config init.";

// ---- What the files are ------------------------------------------------------

struct FileRow {
    QString id;        // the JSON key
    QString label;     // the first column
    QString path;
    bool folder = false;
};

QList<FileRow> fileRows(const Paths &paths) {
    return {
        {"settings", "settings", paths.configFile, false},
        {"window", "window", paths.windowConfigFile, false},
        {"actions", "actions", paths.actionsDir, true},
        {"texts", "texts", paths.catalogsDir, true},
        {"windowFiles", "window files", paths.windowDir, true},
        {"history", "history", paths.historyDir, true},
    };
}

// "not there", or how many files a folder holds.
QString stateOf(const FileRow &row) {
    if (!isThere(row.path))
        return "not there";
    if (!row.folder)
        return "there";
    const qsizetype count = QDir(row.path).entryList(QDir::Files).size();
    return count == 1 ? QString("1 file") : QString("%1 files").arg(count);
}

QStringList settingsIntro() {
    return {
        "Fixer settings: how a run behaves.",
        "",
        "This file is JSON that may carry comments like these and a comma after",
        "the last entry. Every setting is listed with its default and commented",
        "out: to change one, remove the two slashes in front of it. Fixer reads",
        "the file at every run. `fixer config` shows what is in effect and",
        "`fixer doctor` checks the file.",
    };
}

QStringList windowIntro(const Paths &paths) {
    return {
        "Fixer window: how the window of `fixer open` looks and which keys drive it.",
        "",
        "This file is JSON that may carry comments like these and a comma after",
        "the last entry. Every setting is listed with its default and commented",
        "out: to change one, remove the two slashes in front of it. The window",
        "reads the file again whenever it changes, so an edit shows at once.",
        "",
        "For anything these settings do not reach, `fixer open --eject` copies the",
        "window's own QML files to " + paths.windowDir + ",",
        "where they can be changed freely.",
    };
}

// ---- fixer config ------------------------------------------------------------

// "  * key   value   (default: 30)" for a changed setting, "    key   value"
// otherwise.
QList<QStringList> settingRows(const QList<SettingInfo> &settings) {
    QList<QStringList> rows;
    for (const SettingInfo &setting : settings) {
        const bool changed = setting.value != setting.defaultValue;
        QString value = settingText(setting.value);
        if (changed)
            value += "   (default: " + settingText(setting.defaultValue) + ')';
        rows << QStringList{(changed ? "  * " : "    ") + setting.key, value};
    }
    return rows;
}

QJsonObject settingsJson(const QList<SettingInfo> &settings) {
    QJsonObject object;
    for (const SettingInfo &setting : settings)
        object.insert(setting.key, setting.value);
    return object;
}

int showConfig(const QStringList &arguments) {
    Command command("config",
                    "Show every file Fixer reads and every setting in effect. All the files are optional; "
                    "fixer config init writes the two settings files with every setting commented out and explained.");
    command.json();
    command.process(arguments);
    if (command.argumentCount() > 1)
        return fail("fixer config takes no arguments. " + configUsage);

    Context context;
    const Paths &paths = context.paths();
    QStringList unknown;
    QStringList problems;
    QStringList warnings;

    // A file with a mistake is reported, and its settings are shown as the
    // defaults, which is what is in effect until the mistake is fixed.
    QStringList unknownSettings;
    Result<Config> settings = Config::load(paths.configFile, &unknownSettings);
    if (!settings.ok())
        problems << settings.error().message;
    for (const QString &key : unknownSettings)
        unknown << "config.json: " + singleLine(key, 60);
    // Said apart from the unknown keys: it changes what Fixer does (nothing
    // is deleted from history meanwhile). The settings are all in effect, so
    // it is no reason to fail.
    if (settings.ok() && !settings.value().retentionWarning().isEmpty())
        warnings << settings.value().retentionWarning();

    QStringList unknownWindow;
    Result<WindowConfig> window = WindowConfig::load(paths.windowConfigFile, &unknownWindow);
    if (!window.ok())
        problems << window.error().message;
    for (const QString &key : unknownWindow)
        unknown << "window.json: " + singleLine(key, 60);

    // A catalog that cannot be used changes nothing but the wording. It is
    // said here, where the files are looked at, and does not make the command
    // fail: the settings it was asked for are all there.
    const QStringList catalogProblems = userCatalogProblems(paths.catalogsDir);

    const QList<SettingInfo> settingsList = (settings.ok() ? settings.value() : Config{}).describe();
    const QList<SettingInfo> windowList = (window.ok() ? window.value() : WindowConfig{}).describe();

    if (command.wantsJson()) {
        QJsonObject files;
        for (const FileRow &row : fileRows(paths))
            files.insert(row.id, QJsonObject{{"path", row.path}, {"exists", isThere(row.path)}});
        print(QJsonObject{{"files", files},
                          {"settings", settingsJson(settingsList)},
                          {"window", settingsJson(windowList)},
                          {"problems", QJsonArray::fromStringList(problems)},
                          {"warnings", QJsonArray::fromStringList(warnings)},
                          {"catalogProblems", QJsonArray::fromStringList(catalogProblems)},
                          {"unknownKeys", QJsonArray::fromStringList(unknown)}});
        return problems.isEmpty() ? 0 : 1;
    }

    print(stdout, "Files (each is optional; without it the defaults apply):");
    QList<QStringList> rows;
    for (const FileRow &row : fileRows(paths))
        rows << QStringList{"  " + row.label, row.path, stateOf(row)};
    for (const QString &line : alignedRows(rows))
        print(stdout, line);

    print(stdout, QString());
    print(stdout, "config.json, how a run behaves:");
    for (const QString &line : alignedRows(settingRows(settingsList)))
        print(stdout, line);

    print(stdout, QString());
    print(stdout, "window.json, how the window looks and its keys:");
    for (const QString &line : alignedRows(settingRows(windowList)))
        print(stdout, line);

    print(stdout, QString());
    print(stdout, "A setting marked * differs from its default. fixer config init writes both files with every");
    print(stdout, "setting commented out and explained; fixer open --eject copies the window's QML for editing.");
    for (const QString &key : unknown)
        print(stderr, QString("Unknown key in %1.").arg(key));
    for (const QString &warning : warnings)
        print(stderr, warning);
    for (const QString &problem : catalogProblems)
        print(stderr, problem);
    for (const QString &problem : problems)
        print(stderr, problem);
    return problems.isEmpty() ? 0 : 1;
}

// ---- fixer config init -------------------------------------------------------

int initConfig(const QStringList &arguments) {
    Command command("config",
                    "Write config.json and window.json with every setting commented out and explained. A file "
                    "that is already there is left alone.");
    command.positional("init", "The subcommand.", "init");
    command.process(arguments);
    if (command.argumentCount() > 2)
        return fail("fixer config init takes no arguments.");

    Context context;
    const Paths &paths = context.paths();
    struct Template {
        QString path;
        QString text;
    };
    const QList<Template> templates{
        {paths.configFile, settingsTemplate(settingsIntro(), Config{}.describe())},
        {paths.windowConfigFile, settingsTemplate(windowIntro(paths), WindowConfig{}.describe())},
    };
    if (!QDir().mkpath(paths.configDir))
        return fail(QString("The folder %1 could not be created.").arg(paths.configDir));
    for (const Template &file : templates) {
        // A link counts as there even when it leads nowhere today: writing
        // the file would replace the link its owner made.
        if (isThere(file.path)) {
            print(stdout, QString("%1 is already there; it was left alone.").arg(file.path));
            continue;
        }
        const VoidResult written = writeFileAtomically(file.path, file.text.toUtf8(), false);
        if (!written.ok())
            return fail(written.error().message);
        print(stdout, QString("Wrote %1.").arg(file.path));
    }
    return 0;
}

} // namespace

int config(const QStringList &arguments) {
    const QString word = subcommandWord(arguments);
    if (word.isEmpty())
        return showConfig(arguments);
    if (word == "init")
        return initConfig(arguments);
    return fail(QString("fixer config has no subcommand \"%1\". %2").arg(singleLine(word, 40), configUsage));
}

// ---- fixer open --------------------------------------------------------------

int open(const QStringList &arguments) {
    // Everything after the command word belongs to the window program, --help
    // included: it knows its own options.
    const QStringList passed = arguments.mid(2);
    const QString program = findWindowProgram(QCoreApplication::applicationDirPath());
    if (program.isEmpty())
        return fail("This copy of Fixer has no window program. fixer history and fixer last show the results.");

    // With a window already open, a plain `fixer open` brings that one
    // forward: a second window would only show the same list.
    if (passed.isEmpty()) {
        SystemProcessRunner runner;
        const QString address = openWindowAddress(runner);
        if (!address.isEmpty() && focusWindow(runner, address))
            return 0;
    }

    // This process becomes the window program, so the launcher and the
    // compositor see one process and nothing waits for a child.
    QList<QByteArray> words{QFile::encodeName(program)};
    for (const QString &word : passed)
        words << word.toLocal8Bit();
    std::vector<char *> argv;
    for (QByteArray &word : words)
        argv.push_back(word.data());
    argv.push_back(nullptr);
    ::execv(argv.front(), argv.data());
    return fail(QString("The window could not be started: %1.").arg(QString::fromLocal8Bit(std::strerror(errno))));
}

} // namespace fixer::cli
