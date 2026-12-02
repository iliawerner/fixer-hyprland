// fixer — rewrites the selected text with an AI model, from a hotkey, on Hyprland.

#include <QCoreApplication>
#include <QString>
#include <QStringList>

#include <cstdio>

#include "cli.h"

int main(int argc, char *argv[]) {
    // No command here needs a display, so this is a QCoreApplication: nothing
    // of Qt's GUI is loaded on the way to a hotkey's request. The window is
    // another program, which `fixer open` turns into (see open.h).
    QCoreApplication app(argc, argv);
    app.setApplicationName("fixer");
    app.setApplicationVersion(FIXER_VERSION);

    const QString first = argc > 1 ? QString::fromLocal8Bit(argv[1]) : QString();
    if (first == "--version" || first == "-v") {
        printf("fixer %s\n", qPrintable(app.applicationVersion()));
        return 0;
    }
    // Bare fixer prints help, as a command line tool should.
    if (argc == 1 || first == "--help" || first == "-h")
        return fixer::runCli({"fixer", "help"});
    if (fixer::isCliCommand(first))
        return fixer::runCli(QStringList{"fixer"} + app.arguments().mid(1));
    fprintf(stderr, "There is no fixer command named %s. Run fixer help for the list.\n", qPrintable(first));
    return 1;
}
