#include <QFile>
#include <QProcessEnvironment>
#include <QTemporaryDir>
#include <QtTest>

#include "actions.h"
#include "binds.h"
#include "fakes.h"

using namespace fixer;

namespace {

Action action(const QString &file, const QString &name, bool enabled = true) {
    Action made;
    made.file = file;
    made.name = name;
    made.enabled = enabled;
    made.prompt = "Prompt: {text}";
    return made;
}

// Two enabled actions with a disabled one between them, which must be left out.
QList<Action> threeActions() {
    return {action("fix-grammar", "Fix grammar"), action("translate", "Translate", false),
            action("shorten", "Make it shorter")};
}

// An environment whose PATH is only `folder`, so nothing of this machine is found.
QProcessEnvironment environmentWithPath(const QString &folder) {
    QProcessEnvironment environment;
    environment.insert("PATH", folder);
    return environment;
}

bool writeExecutable(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    file.close();
    return QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
}

bool allAreComments(const QStringList &lines) {
    for (const QString &line : lines) {
        if (!line.startsWith("-- "))
            return false;
    }
    return !lines.isEmpty();
}

} // namespace

class BindsTests : public QObject {
    Q_OBJECT

private slots:
    void omarchyLinesForEnabledActionsThenCancel() {
        QCOMPARE(bindLines(threeActions(), BindStyle::Omarchy),
                 (QStringList{
                     "o.bind(\"SUPER + ALT + <KEY>\", \"Fixer: Fix grammar\", \"fixer run fix-grammar\")",
                     "o.bind(\"SUPER + ALT + <KEY>\", \"Fixer: Make it shorter\", \"fixer run shorten\")",
                     "o.bind(\"SUPER + ALT + <KEY>\", \"Fixer: cancel\", \"fixer cancel\")",
                 }));
    }

    void hyprlandLinesForEnabledActionsThenCancel() {
        QCOMPARE(bindLines(threeActions(), BindStyle::Hyprland),
                 (QStringList{
                     "hl.bind(\"SUPER + ALT + <KEY>\", hl.dsp.exec_cmd(\"fixer run fix-grammar\"))",
                     "hl.bind(\"SUPER + ALT + <KEY>\", hl.dsp.exec_cmd(\"fixer run shorten\"))",
                     "hl.bind(\"SUPER + ALT + <KEY>\", hl.dsp.exec_cmd(\"fixer cancel\"))",
                 }));
    }

    void cancelLineIsLastEvenWithoutActions() {
        QCOMPARE(bindLines({}, BindStyle::Omarchy),
                 QStringList{"o.bind(\"SUPER + ALT + <KEY>\", \"Fixer: cancel\", \"fixer cancel\")"});
        QCOMPARE(bindLines({action("off", "Off", false)}, BindStyle::Hyprland),
                 QStringList{"hl.bind(\"SUPER + ALT + <KEY>\", hl.dsp.exec_cmd(\"fixer cancel\"))"});
        const QStringList lines = bindLines(threeActions(), BindStyle::Omarchy);
        QVERIFY(lines.last().contains("fixer cancel"));
        QCOMPARE(lines.filter("fixer cancel").size(), 1);
    }

    void actionNameIsEscapedForALuaString() {
        // A quote, a backslash and a line break are escaped; the tab and the
        // carriage return are control characters and are dropped.
        const QList<Action> actions{action("quoted", "Say \"hi\" \\ now\r\nplease\t!")};
        QCOMPARE(bindLines(actions, BindStyle::Omarchy).first(),
                 QString("o.bind(\"SUPER + ALT + <KEY>\", \"Fixer: Say \\\"hi\\\" \\\\ now\\nplease!\", \"fixer run quoted\")"));
        // The plain Hyprland line carries no name, so nothing of it can leak in.
        QCOMPARE(bindLines(actions, BindStyle::Hyprland).first(),
                 QString("hl.bind(\"SUPER + ALT + <KEY>\", hl.dsp.exec_cmd(\"fixer run quoted\"))"));
    }

    void nonLatinNamesStayAsTheyAre() {
        const QList<Action> actions{action("ru", QString::fromUtf8("Исправить ошибки"))};
        QCOMPARE(bindLines(actions, BindStyle::Omarchy).first(),
                 QString::fromUtf8("o.bind(\"SUPER + ALT + <KEY>\", \"Fixer: Исправить ошибки\", \"fixer run ru\")"));
    }

    void omarchyPathMeansOmarchy() {
        QTemporaryDir empty;
        QProcessEnvironment environment = environmentWithPath(empty.path());
        environment.insert("OMARCHY_PATH", "/home/user/.local/share/omarchy");
        QVERIFY(detectBindStyle(environment) == BindStyle::Omarchy);
    }

    void omarchyProgramOnPathMeansOmarchy() {
        QTemporaryDir bin;
        QVERIFY(writeExecutable(bin.path() + "/omarchy"));
        QProcessEnvironment environment = environmentWithPath(bin.path());
        environment.insert("OMARCHY_PATH", QString());
        QVERIFY(detectBindStyle(environment) == BindStyle::Omarchy);
    }

    void neitherMeansPlainHyprland() {
        QTemporaryDir empty;
        QProcessEnvironment environment = environmentWithPath(empty.path());
        QVERIFY(detectBindStyle(environment) == BindStyle::Hyprland);
        // An empty OMARCHY_PATH counts as unset, and an empty PATH finds nothing.
        environment.insert("OMARCHY_PATH", QString());
        environment.insert("PATH", QString());
        QVERIFY(detectBindStyle(environment) == BindStyle::Hyprland);
    }

    void omarchyInstructionsNameBindingsLuaAndTheChecks() {
        const QStringList lines = bindInstructions(BindStyle::Omarchy);
        QVERIFY(allAreComments(lines));
        const QString text = lines.join('\n');
        QVERIFY(text.contains("~/.config/hypr/bindings.lua"));
        QVERIFY(text.contains("<KEY>"));
        QVERIFY(text.contains("omarchy menu keybindings --print"));
        QVERIFY(text.contains("hyprctl reload"));
        QVERIFY(text.contains("hyprctl configerrors"));
        QVERIFY(text.contains("Ctrl+Alt+Space"));
        QVERIFY(!text.contains("hyprland.lua"));
    }

    void hyprlandInstructionsNameHyprlandLua() {
        const QStringList lines = bindInstructions(BindStyle::Hyprland);
        QVERIFY(allAreComments(lines));
        const QString text = lines.join('\n');
        QVERIFY(text.contains("hyprland.lua"));
        QVERIFY(text.contains("<KEY>"));
        QVERIFY(text.contains("hyprctl reload"));
        QVERIFY(text.contains("hyprctl configerrors"));
        QVERIFY(!text.contains("bindings.lua"));
        QVERIFY(!text.contains("omarchy"));
    }
};

QTEST_GUILESS_MAIN(BindsTests)
#include "binds_tests.moc"
