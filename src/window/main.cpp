// fixer-window — the window of Fixer: past operations, their results, the key.
// `fixer open` starts it.

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QGuiApplication>
#include <QIcon>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QSGRendererInterface>

#include <cstdio>
#include <cstring>

#include "app.h"
#include "demo.h"
#include "open.h"
#include "textutil.h"

namespace {

const char usage[] =
    "Usage: fixer open [options]\n"
    "\n"
    "Opens the window: past operations with their source and result, the state\n"
    "of the Gemini key, and the keys that copy, repeat and delete. Press ? in the\n"
    "window for its keys.\n"
    "\n"
    "Options:\n"
    "  --builtin          Use the built-in window even when your own QML is in\n"
    "                     ~/.config/fixer/window\n"
    "  --eject            Copy the window's QML files to ~/.config/fixer/window,\n"
    "                     where they can be changed freely, and exit. Files that\n"
    "                     are already there are left alone\n"
    "  --to <folder>      With --eject: copy them to this folder instead, to\n"
    "                     compare a new version with your own copy\n"
    "  --force            With --eject: replace the files that are already\n"
    "                     there. Your changes to them are lost\n"
    "  --size <WxH>       Open at this size, for example 1200x800\n"
    "  --grab <file.png>  Render the window without a desktop, save a picture of\n"
    "                     it and exit\n"
    "  --demo             Show made-up operations instead of your history, and\n"
    "                     touch nothing of yours: for a screenshot\n"
    "  --row <n>          Start with the n-th operation selected (1 is the newest)\n"
    "  --show <what>      Start showing the keys (help), the key prompt (key) or\n"
    "                     the delete question (confirm)\n"
    "  -h, --help         Show this help\n"
    "  -v, --version      Show the version\n"
    "\n"
    "How the window looks and its keys are set in ~/.config/fixer/window.json;\n"
    "fixer config shows every setting.\n";

// Whether `option` is among the arguments, as "--name" or "--name=value".
bool has(int argc, char *argv[], const char *option) {
    const size_t length = std::strlen(option);
    for (int index = 1; index < argc; ++index) {
        if (std::strncmp(argv[index], option, length) == 0 && (argv[index][length] == '\0' || argv[index][length] == '='))
            return true;
    }
    return false;
}

// The value of "--name value" or "--name=value"; empty when there is none.
QString valueOf(int argc, char *argv[], const char *option) {
    const size_t length = std::strlen(option);
    for (int index = 1; index < argc; ++index) {
        if (std::strncmp(argv[index], option, length) != 0)
            continue;
        if (argv[index][length] == '=')
            return QString::fromLocal8Bit(argv[index] + length + 1);
        if (argv[index][length] == '\0' && index + 1 < argc)
            return QString::fromLocal8Bit(argv[index + 1]);
    }
    return {};
}

void print(FILE *stream, const QString &line) {
    const QByteArray bytes = line.toUtf8() + '\n';
    fwrite(bytes.constData(), 1, size_t(bytes.size()), stream);
}

int eject(int argc, char *argv[]) {
    // Copying files needs no display.
    QCoreApplication app(argc, argv);
    // Every argument is checked: a mistyped --to must not end in files
    // written to the user's own folder, which from then on is the window.
    for (int index = 1; index < argc; ++index) {
        const QByteArray word(argv[index]);
        if (word == "--eject" || word == "--force" || word.startsWith("--to="))
            continue;
        if (word == "--to") {
            ++index;   // and its folder
            continue;
        }
        print(stderr, QString("fixer open --eject does not take \"%1\": its options are --to <folder> and --force. "
                              "Run fixer open --help for the options.")
                          .arg(fixer::singleLine(QString::fromLocal8Bit(word), 60)));
        return 1;
    }
    const QString ownFolder = fixer::Paths::fromEnvironment().windowDir;
    QString folder = ownFolder;
    if (has(argc, argv, "--to")) {
        const QString named = valueOf(argc, argv, "--to");
        if (named.isEmpty() || named.startsWith('-')) {
            print(stderr, "--to takes the folder to copy the files to.");
            return 1;
        }
        folder = QDir::cleanPath(QDir::current().absoluteFilePath(named));
    }
    const fixer::Result<QStringList> written = fixer::WindowApp::eject(folder, has(argc, argv, "--force"));
    if (!written.ok()) {
        print(stderr, written.error().message);
        return 1;
    }
    for (const QString &file : written.value())
        print(stdout, QString("Wrote %1.").arg(file));
    const qsizetype kept = fixer::WindowApp::builtInFiles().size() - written.value().size();
    if (kept > 0)
        print(stdout, QString("%1 already there and left alone; --force replaces them.")
                          .arg(kept == 1 ? QString("1 file was") : QString("%1 files were").arg(kept)));
    if (folder == ownFolder)
        print(stdout, QString("fixer open now shows the window from %1; fixer open --builtin shows the original.")
                          .arg(folder));
    return 0;
}

} // namespace

int main(int argc, char *argv[]) {
    if (has(argc, argv, "--help") || has(argc, argv, "-h")) {
        fputs(usage, stdout);
        return 0;
    }
    if (has(argc, argv, "--version") || has(argc, argv, "-v")) {
        printf("fixer %s\n", FIXER_VERSION);
        return 0;
    }
    if (has(argc, argv, "--eject"))
        return eject(argc, argv);

    // A picture needs no desktop and must not put a window on one: it is
    // always rendered in memory, whatever platform the session names.
    if (has(argc, argv, "--grab"))
        qputenv("QT_QPA_PLATFORM", "offscreen");
    // A picture and the made-up window are for looking, on any machine, by
    // anyone: they leave nothing behind, so Qt does not keep the compiled
    // QML in ~/.cache/fixer as it does for the window proper.
    if (has(argc, argv, "--grab") || has(argc, argv, "--demo"))
        qputenv("QML_DISABLE_DISK_CACHE", "1");
    if (qgetenv("QT_QPA_PLATFORM") == "offscreen")
        QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);

    QGuiApplication app(argc, argv);
    app.setApplicationName("fixer");
    app.setApplicationVersion(FIXER_VERSION);
    // Matches the window to fixer.desktop, so the compositor (Wayland app id)
    // and the launcher pick up the installed icon, and `fixer open` finds the
    // window that is already open by its class.
    app.setDesktopFileName(fixer::windowAppId);
    app.setWindowIcon(QIcon::fromTheme("fixer"));

    QCommandLineParser parser;
    parser.addOption(QCommandLineOption("builtin"));
    parser.addOption(QCommandLineOption("demo"));
    parser.addOption(QCommandLineOption("row", QString(), "n"));
    parser.addOption(QCommandLineOption("show", QString(), "what"));
    parser.addOption(QCommandLineOption("size", QString(), "WxH"));
    parser.addOption(QCommandLineOption("grab", QString(), "file"));
    if (!parser.parse(app.arguments()) || !parser.positionalArguments().isEmpty()) {
        const QString problem = parser.positionalArguments().isEmpty()
                                    ? parser.errorText()
                                    : QString("fixer open takes no argument \"%1\".").arg(parser.positionalArguments().first());
        print(stderr, problem + " Run fixer open --help for the options.");
        return 1;
    }

    fixer::WindowOptions options;
    options.builtInOnly = parser.isSet("builtin");
    options.version = FIXER_VERSION;
    options.fixerProgram = fixer::findFixerProgram(QCoreApplication::applicationDirPath());
    // For trying a theme: a folder laid out like Omarchy's "current" one, with
    // theme/colors.toml in it, read instead of the real one.
    options.themeDirectory = qEnvironmentVariable("FIXER_OMARCHY_CURRENT");
    const QString show = parser.value("show");
    if (parser.isSet("show") && show != "help" && show != "key" && show != "confirm") {
        print(stderr, "--show takes help, key or confirm.");
        return 1;
    }
    options.startMode = show;
    if (parser.isSet("row")) {
        bool isNumber = false;
        options.startRow = parser.value("row").toInt(&isNumber);
        if (!isNumber || options.startRow < 1) {
            print(stderr, "--row takes a number, 1 for the newest operation.");
            return 1;
        }
    }
    if (parser.isSet("size")) {
        static const QRegularExpression pattern("^([1-9][0-9]{2,3})x([1-9][0-9]{2,3})$");
        const QRegularExpressionMatch match = pattern.match(parser.value("size"));
        if (!match.hasMatch()) {
            print(stderr, "--size takes a width and a height such as 1200x800.");
            return 1;
        }
        options.size = QSize(match.captured(1).toInt(), match.captured(2).toInt());
    }

    // The made-up operations live in a folder that goes away with the window.
    QTemporaryDir demoFolder;
    if (parser.isSet("demo")) {
        const QString root = demoFolder.path();
        options.paths.configDir = root + "/config";
        options.paths.configFile = options.paths.configDir + "/config.json";
        options.paths.actionsDir = options.paths.configDir + "/actions";
        options.paths.stateDir = root + "/state";
        options.paths.historyDir = options.paths.stateDir + "/history";
        options.paths.runtimeDir = root + "/run";
        options.paths.lockFile = options.paths.runtimeDir + "/run.lock";
        options.paths.runFile = options.paths.runtimeDir + "/run.json";
        options.services = std::make_shared<fixer::DemoServices>();
        options.builtInOnly = true;
        if (!demoFolder.isValid() || !fixer::writeDemoFiles(options.paths)) {
            print(stderr, "The made-up operations could not be written.");
            return 1;
        }
    }

    fixer::WindowApp window(options);
    if (!window.load()) {
        for (const QString &error : window.loadErrors())
            print(stderr, error);
        print(stderr, "The window could not be created.");
        return 1;
    }
    // The user's own QML did not load and the built-in window took its place.
    // Qt sends its own complaint to the journal when this is not a terminal,
    // so the reasons are printed here, where `fixer open` was typed.
    for (const QString &error : window.loadErrors())
        print(stderr, error);
    if (parser.isSet("grab")) {
        if (!window.grabTo(parser.value("grab"))) {
            print(stderr, "The picture could not be saved.");
            return 1;
        }
        return 0;
    }
    return app.exec();
}
