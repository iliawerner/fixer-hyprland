#include <QtTest>

#include <QClipboard>
#include <QGuiApplication>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQuickItem>
#include <QQuickWindow>
#include <QAbstractItemModelTester>
#include <QFileSystemWatcher>
#include <QMutex>
#include <QSGRendererInterface>
#include <QSemaphore>
#include <QSignalSpy>
#include <QTcpServer>
#include <QThread>

#include <atomic>

#include <fcntl.h>
#include <sys/stat.h>
#include <time.h>

#include "app.h"
#include "backend.h"
#include "background.h"
#include "fakes.h"
#include "historymodel.h"
#include "textutil.h"
#include "theme.h"
#include "translator.h"
#include "watch.h"

using namespace fixer;
using namespace fixer::test;

// The window without a desktop: its parts one by one, then the real QML
// driven with the keyboard. Background work runs inline unless a test is
// about the threads or the file watchers.

namespace {

// These tests load real QML, and Qt keeps the compiled form of QML in the
// user's cache folder (~/.cache/<program>/qmlcache). A test leaves nothing in
// anybody's home: before the first Qt object exists, the disk cache is
// switched off and the cache folder is pointed at a temporary one.
const bool cacheIsOutOfTheHome = [] {
    static QTemporaryDir cache;
    qputenv("QML_DISABLE_DISK_CACHE", "1");
    qputenv("XDG_CACHE_HOME", cache.path().toUtf8());
    return true;
}();

const QString apiKey = "AIzaWindowTestKey-0123456789";

void writeFile(const QString &path, const QByteArray &contents) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    QVERIFY2(file.open(QIODevice::WriteOnly), qPrintable(path));
    QCOMPARE(file.write(contents), contents.size());
}

const QByteArray tokyoNight =
    "mode = \"dark\"\naccent = \"#7aa2f7\"\nselection = \"#292e42\"\nmuted = \"#414868\"\n"
    "background = \"#1a1b26\"\nforeground = \"#a9b1d6\"\ndark_foreground = \"#565f89\"\n"
    "bright_foreground = \"#c0caf5\"\nred = \"#f7768e\"\nyellow = \"#e0af68\"\ngreen = \"#9ece6a\"\n";
const QByteArray latte =
    "mode = \"light\"\naccent = \"#1e66f5\"\nselection = \"#ccd0da\"\nmuted = \"#acb0be\"\n"
    "background = \"#eff1f5\"\nforeground = \"#4c4f69\"\ndark_foreground = \"#9ca0b0\"\n"
    "bright_foreground = \"#4c4f69\"\nred = \"#d20f39\"\nyellow = \"#df8e1d\"\ngreen = \"#40a02b\"\n";
// Omarchy's White theme: grays that work in a terminal and not as text.
const QByteArray white =
    "mode = \"light\"\naccent = \"#6e6e6e\"\nselection = \"#c0c0c0\"\nmuted = \"#808080\"\n"
    "background = \"#ffffff\"\nforeground = \"#000000\"\ndark_foreground = \"#c0c0c0\"\n"
    "bright_foreground = \"#000000\"\nred = \"#2a2a2a\"\nyellow = \"#4a4a4a\"\ngreen = \"#3a3a3a\"\n";

// Stands in for the keyring, Gemini, the clipboard and other programs.
struct FakeServices final : WindowServices {
    SecretLookup found;
    VoidResult storeResult = success();
    Result<QStringList> models = QStringList{"models/a", "models/b", "models/c"};
    VoidResult copyResult = success();
    bool startResult = true;
    Result<bool> cancelResult = false;

    QStringList storedKeys;
    QStringList testedKeys;
    QList<QByteArray> copied;
    QList<QPair<QString, QStringList>> started;
    int lookups = 0;
    int tidied = 0;
    bool stopped = false;

    SecretLookup lookupKey() override {
        ++lookups;
        return found;
    }
    VoidResult storeKey(const QString &key) override {
        storedKeys << key;
        if (storeResult.ok() && found.source != SecretLookup::Source::Environment)
            found = SecretLookup{SecretLookup::Source::Keyring, key, std::nullopt};
        return storeResult;
    }
    Result<QStringList> listModels(const QString &key) override {
        testedKeys << key;
        return models;
    }
    VoidResult copyText(const QByteArray &utf8) override {
        copied << utf8;
        return copyResult;
    }
    bool start(const QString &program, const QStringList &arguments) override {
        started << qMakePair(program, arguments);
        return startResult;
    }
    Result<bool> cancelRun() override { return cancelResult; }
    void tidyHistory() override { ++tidied; }
    void stopRequests() override { stopped = true; }
};

// A keyring whose first lookup answers only when the test lets it, and then
// with what was true when it was asked. For the order in which answers arrive.
struct GatedServices final : WindowServices {
    QSemaphore gate;
    QMutex mutex;
    int lookups = 0;
    QStringList stored;

    SecretLookup lookupKey() override {
        int number = 0;
        {
            const QMutexLocker locker(&mutex);
            number = ++lookups;
        }
        if (number == 1) {
            gate.acquire();
            return SecretLookup{};   // "no key": what the keyring held when this one was asked
        }
        const QMutexLocker locker(&mutex);
        return stored.isEmpty() ? SecretLookup{}
                                : SecretLookup{SecretLookup::Source::Keyring, stored.last(), std::nullopt};
    }
    VoidResult storeKey(const QString &key) override {
        if (gateStore)
            storeGate.acquire();
        const QMutexLocker locker(&mutex);
        stored << key;
        return success();
    }
    QSemaphore storeGate;
    std::atomic<bool> gateStore{false};   // a save waits for the keyring as well
    Result<QStringList> listModels(const QString &) override { return QStringList{"models/a", "models/b"}; }
    VoidResult copyText(const QByteArray &) override {
        ++copies;
        return success();
    }
    std::atomic<int> copies{0};
    bool start(const QString &, const QStringList &) override { return true; }
    Result<bool> cancelRun() override { return false; }
    void tidyHistory() override {}
    void stopRequests() override {}
};

// A home of its own with history in it, and the parts of a window on it.
struct World {
    TempHome home;
    QTemporaryDir omarchy;      // Omarchy's "current" folder
    FakeClock clock;
    std::shared_ptr<FakeServices> services = std::make_shared<FakeServices>();

    World() {
        home.paths.windowConfigFile = home.paths.configDir + "/window.json";
        home.paths.catalogsDir = home.paths.configDir + "/i18n";
        home.paths.windowDir = home.paths.configDir + "/window";
        writeFile(omarchy.filePath("theme/colors.toml"), tokyoNight);
    }

    QString languageFile() const { return omarchy.filePath("language"); }

    // Adds an operation that started `minutesAgo` and returns it as stored.
    HistoryEntry add(int minutesAgo, const QString &action, EntryStatus status,
                     std::optional<DeliveryOutcome> delivery = std::nullopt, const QString &source = "source text",
                     const QString &result = {}, const QString &error = {}, const QString &retryOf = {}) {
        HistoryStore store(home.paths.historyDir, clock);
        HistoryEntry entry = store.begin();
        entry.createdAt = QDateTime::currentDateTimeUtc().addSecs(-60LL * minutesAgo);
        entry.action.file = "fix-grammar";
        entry.action.name = action;
        entry.action.promptTemplate = "{text}";
        entry.action.modelName = "models/gemini-3.6-flash";
        entry.windowClass = "chromium";
        entry.sourceText = source;
        entry.result = result;
        entry.errorMessage = error;
        entry.retryOf = retryOf;
        entry.status = status;
        entry.stage = status == EntryStatus::Succeeded ? EntryStage::Delivery : EntryStage::Generation;
        entry.delivery = delivery;
        const VoidResult saved = store.save(entry);
        if (!saved.ok())
            qWarning("the test entry was not saved");
        return entry;
    }

    void addThree() {
        add(30, "Oldest", EntryStatus::Failed, std::nullopt, "third source", {}, "HTTP 500: Internal error.");
        add(20, "Middle", EntryStatus::Succeeded, DeliveryOutcome::Copied, "second source", "second result");
        add(10, "Newest", EntryStatus::Succeeded, DeliveryOutcome::PasteSent, "first source", "first result");
    }

    WindowOptions options(bool inlineWork = true) const {
        WindowOptions options;
        options.paths = home.paths;
        options.themeDirectory = omarchy.path();
        options.languageFile = languageFile();
        options.services = services;
        options.inlineWork = inlineWork;
        options.fixerProgram = "/usr/bin/fixer";
        options.version = "9.9.9";
        return options;
    }
};

// Sets when a file or a folder was last changed.
bool setModified(const QString &path, const QDateTime &when) {
    const qint64 ms = when.toMSecsSinceEpoch();
    struct timespec times[2];
    times[0].tv_sec = times[1].tv_sec = time_t(ms / 1000);
    times[0].tv_nsec = times[1].tv_nsec = long(ms % 1000) * 1000000L;
    return ::utimensat(AT_FDCWD, QFile::encodeName(path).constData(), times, 0) == 0;
}

// Every item of a window, depth first.
QList<QQuickItem *> itemsOf(QQuickItem *root) {
    QList<QQuickItem *> items{root};
    for (QQuickItem *child : root->childItems())
        items += itemsOf(child);
    return items;
}

// The item with this name. Searched from the window itself: what a QML file
// declares belongs to the object it is declared in, not to the content item.
QQuickItem *named(QQuickWindow *window, const QString &objectName) {
    QQuickItem *item = window->findChild<QQuickItem *>(objectName);
    if (!item)
        qFatal("the window has no item named %s", qPrintable(objectName));
    return item;
}

// The text of the first item called `inner` inside the item called `outer`.
QString textIn(QQuickWindow *window, const QString &outer, const QString &inner) {
    QQuickItem *item = named(window, outer);
    QQuickItem *text = item ? item->findChild<QQuickItem *>(inner) : nullptr;
    return text ? text->property("text").toString() : QString("<no such item>");
}

void activate(QQuickWindow *window) {
    window->show();
    window->requestActivate();
    QVERIFY(QTest::qWaitForWindowActive(window));
}

void type(QQuickWindow *window, const QString &text) {
    for (const QChar character : text)
        QTest::keyClick(window, character.toLatin1());
}

// What QML complained about while a test ran.
QStringList qmlWarnings;
QtMessageHandler previousHandler = nullptr;
void collectWarnings(QtMsgType type, const QMessageLogContext &context, const QString &message) {
    if (type == QtWarningMsg && (message.contains("qrc:/window") || message.contains(".qml")))
        qmlWarnings << message;
    if (previousHandler)
        previousHandler(type, context, message);
}

} // namespace

class WindowTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
        previousHandler = qInstallMessageHandler(collectWarnings);
    }
    void init() { qmlWarnings.clear(); }
    void cleanup() { QVERIFY2(qmlWarnings.isEmpty(), qPrintable(qmlWarnings.join('\n'))); }
    void cleanupTestCase() {
        // Nothing was cached, not even in the temporary folder: what the
        // tests switch off is really off.
        QVERIFY(cacheIsOutOfTheHome);
        const QDir cache(qEnvironmentVariable("XDG_CACHE_HOME"));
        QVERIFY(cache.exists());
        QVERIFY2(cache.entryList(QDir::AllEntries | QDir::NoDotAndDotDot).isEmpty(),
                 qPrintable(cache.entryList(QDir::AllEntries | QDir::NoDotAndDotDot).join(' ')));
    }

    // ---- Theme ----

    void withoutOmarchyTheBuiltInPaletteIsUsed() {
        QTemporaryDir dir;
        Theme theme(dir.path());
        QVERIFY(theme.background().isValid());
        QVERIFY(Theme::contrast(theme.foreground(), theme.background()) >= 4.5);
        QCOMPARE(theme.fontSize(), 13);
        QCOMPARE(theme.radius(), 0);
        QCOMPARE(theme.borderWidth(), 1);
        QVERIFY(!theme.fontFamily().isEmpty());
        QVERIFY(theme.cellWidth() > 1);
        QVERIFY(theme.lineHeight() >= theme.fontSize());
        QVERIFY(theme.problems().isEmpty());
    }

    void colorsComeFromColorsToml() {
        World world;
        Theme theme(world.omarchy.path());
        QCOMPARE(theme.background(), QColor("#1a1b26"));
        QCOMPARE(theme.foreground(), QColor("#a9b1d6"));
        QCOMPARE(theme.accent(), QColor("#7aa2f7"));
        QCOMPARE(theme.selection(), QColor("#292e42"));
        QCOMPARE(theme.ok(), QColor("#9ece6a"));
        QCOMPARE(theme.error(), QColor("#f7768e"));
        QVERIFY(theme.dark());
    }

    void everyRoleCanBeReadInEveryKindOfTheme_data() {
        QTest::addColumn<QByteArray>("colors");
        QTest::addColumn<bool>("dark");
        QTest::newRow("tokyo night") << tokyoNight << true;
        QTest::newRow("catppuccin latte") << latte << false;
        QTest::newRow("white") << white << false;
        QTest::newRow("no theme") << QByteArray() << true;
        QTest::newRow("only two colors") << QByteArray("background = \"#202020\"\nforeground = \"#303030\"\n") << true;
    }

    void everyRoleCanBeReadInEveryKindOfTheme() {
        QFETCH(QByteArray, colors);
        QFETCH(bool, dark);
        QTemporaryDir dir;
        if (!colors.isEmpty())
            writeFile(dir.filePath("theme/colors.toml"), colors);
        Theme theme(dir.path());
        QCOMPARE(theme.dark(), dark);
        const QColor background = theme.background();
        QVERIFY(Theme::contrast(theme.foreground(), background) >= 4.49);
        QVERIFY(Theme::contrast(theme.bright(), background) >= 4.49);
        QVERIFY(Theme::contrast(theme.dim(), background) >= 3.49);
        for (const char *role : {"accent", "ok", "warning", "error"})
            QVERIFY2(Theme::contrast(theme.color(role), background) >= 2.99, role);
        QVERIFY(Theme::contrast(theme.border(), background) >= 1.49);
        QVERIFY(Theme::contrast(theme.selection(), background) >= 1.19);
        QVERIFY(Theme::contrast(theme.selectionText(), theme.selection()) >= 4.49);
    }

    void aColorThatIsAlreadyReadableIsLeftAlone() {
        QCOMPARE(Theme::readable(QColor("#a9b1d6"), QColor("#1a1b26"), QColor(Qt::white), 4.5), QColor("#a9b1d6"));
        const QColor moved = Theme::readable(QColor("#c0c0c0"), QColor("#ffffff"), QColor("#000000"), 3.5);
        QVERIFY(moved != QColor("#c0c0c0"));
        QVERIFY(Theme::contrast(moved, QColor("#ffffff")) >= 3.49);
        // No further than needed: still a gray, not black.
        QVERIFY(Theme::contrast(moved, QColor("#ffffff")) < 4.5);
        QVERIFY(qAbs(Theme::contrast(QColor(Qt::black), QColor(Qt::white)) - 21.0) < 0.01);
    }

    void aThemeSwitchIsFollowedLive() {
        World world;
        Theme theme(world.omarchy.path());
        QSignalSpy changed(&theme, &Theme::changed);
        writeFile(world.omarchy.filePath("theme/colors.toml"), latte);
        QTRY_COMPARE(theme.background(), QColor("#eff1f5"));
        QVERIFY(!theme.dark());
        QVERIFY(changed.count() >= 1);
        // The way Omarchy switches: the theme folder is replaced.
        QVERIFY(QDir(world.omarchy.filePath("theme")).removeRecursively());
        writeFile(world.omarchy.filePath("theme/colors.toml"), tokyoNight);
        QTRY_COMPARE(theme.background(), QColor("#1a1b26"));
    }

    void theTextSizeIsOmarchysBaseSize() {
        World world;
        writeFile(world.omarchy.filePath("theme/shell.toml"),
                  "[bar]\nbase-size = 99\nsize = 26\n\n[font]\n# the root of the type scale\nbase-size = 15\n\n[popups]\nbase-size = 40\n");
        Theme theme(world.omarchy.path());
        QCOMPARE(theme.fontSize(), 15);
        QCOMPARE(Theme::readBaseSize(world.omarchy.filePath("theme/none.toml")), 0);
        writeFile(world.omarchy.filePath("theme/odd.toml"), "[font]\nbase-size = 400\n");
        QCOMPARE(Theme::readBaseSize(world.omarchy.filePath("theme/odd.toml")), 0);
    }

    void windowJsonIsLaidOverTheTheme() {
        World world;
        Theme theme(world.omarchy.path());
        WindowConfig config;
        config.fontSize = 18;
        config.radius = 7;
        config.borderWidth = 2;
        config.listWidth = 60;
        config.colors.insert("accent", "#ff8800");
        config.colors.insert("dim", "yellow");
        config.colors.insert("border", "no_such_color");
        config.fontFamily = "No Such Font 12345";
        theme.setConfig(config);
        QCOMPARE(theme.fontSize(), 18);
        QCOMPARE(theme.radius(), 7);
        QCOMPARE(theme.borderWidth(), 2);
        QCOMPARE(theme.listWidth(), 60);
        QCOMPARE(theme.accent(), QColor("#ff8800"));
        QCOMPARE(theme.dim(), QColor("#e0af68"));
        // What cannot be used is said, and the usual value stays.
        QCOMPARE(theme.border(), QColor("#414868"));
        QCOMPARE(theme.problems().size(), 2);
        QVERIFY(theme.problems().at(0).contains("color_border"));
        QVERIFY(theme.problems().at(1).contains("No Such Font 12345"));
        QVERIFY(theme.fontFamily() != "No Such Font 12345");
        // A color named after the theme follows the theme.
        writeFile(world.omarchy.filePath("theme/colors.toml"), latte);
        QTRY_COMPARE(theme.dim(), QColor("#df8e1d"));
        QCOMPARE(theme.accent(), QColor("#ff8800"));
    }

    void cornersFollowHyprlandsRounding() {
        World world;
        const QString response = world.omarchy.filePath("response.json");
        const QString command = world.omarchy.filePath("hyprctl");
        writeFile(command, "#!/bin/sh\ncat '" + response.toUtf8() + "'\n");
        QVERIFY(QFile::setPermissions(command, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        writeFile(response, "{\"int\":6}");
        Theme theme(world.omarchy.path(), command);
        QTRY_COMPARE(theme.radius(), 6);
        writeFile(response, "{\"int\":0}");
        theme.refreshRounding();
        QTRY_COMPARE(theme.radius(), 0);
        // A setting wins over Hyprland.
        WindowConfig config;
        config.radius = 3;
        theme.setConfig(config);
        QCOMPARE(theme.radius(), 3);
    }

    // ---- Translator ----

    void withoutALanguageTheWindowIsEnglish() {
        World world;
        Translator translator(world.home.paths.catalogsDir, world.languageFile());
        QCOMPARE(translator.text("history"), QString("history"));
        QVERIFY(translator.translate("Main", "history").isNull()
                || translator.translate("Main", "history") == "history");
    }

    void theLanguageFileIsFollowedLive() {
        World world;
        Translator translator(world.home.paths.catalogsDir, world.languageFile());
        QSignalSpy changed(&translator, &Translator::changed);
        writeFile(world.languageFile(), "ru\n");
        QTRY_COMPARE(translator.language(), QString("ru"));
        QVERIFY(changed.count() >= 1);
        QCOMPARE(translator.text("history"), QString("история"));
        QCOMPARE(translator.translate("Main", "source"), QString("исходник"));
    }

    void countedStringsTakeTheLanguagesForms() {
        World world;
        writeFile(world.languageFile(), "ru\n");
        Translator translator(world.home.paths.catalogsDir, world.languageFile());
        QCOMPARE(translator.translate("Main", "%n operations", nullptr, 1), QString("%n операция"));
        QCOMPARE(translator.translate("Main", "%n operations", nullptr, 3), QString("%n операции"));
        QCOMPARE(translator.translate("Main", "%n operations", nullptr, 11), QString("%n операций"));
        QCOMPARE(Translator::pluralCategory("ru", 21), QString("one"));
        QCOMPARE(Translator::pluralCategory("en", 1), QString("one"));
        QCOMPARE(Translator::pluralCategory("ja", 1), QString("other"));
        // English needs its own forms: "1 operation", "2 operations".
        Translator english(world.home.paths.catalogsDir, world.omarchy.filePath("no-language"));
        QCOMPARE(english.translate("Main", "%n operations", nullptr, 1), QString("%n operation"));
        QCOMPARE(english.translate("Main", "%n operations", nullptr, 2), QString("%n operations"));
    }

    void aLanguageSpeltByHandCountsLikeTheLanguageItIs() {
        // The forms of the language as written, else of the language without
        // its region, however the code is spelt.
        QCOMPARE(Translator::pluralCategory("pt-BR", 0), QString("one"));
        QCOMPARE(Translator::pluralCategory("pt-br", 0), QString("one"));
        QCOMPARE(Translator::pluralCategory("pt", 0), QString("other"));
        QCOMPARE(Translator::pluralCategory("pt_PT", 0), QString("other"));
        QCOMPARE(Translator::pluralCategory("ru-UA", 3), QString("few"));
        QCOMPARE(Translator::pluralCategory("RU", 5), QString("many"));
        QCOMPARE(Translator::pluralCategory("zh-HK", 1), QString("other"));
        QCOMPARE(Translator::pluralCategory("es-AR", 1000000), QString("many"));
        QCOMPARE(Translator::pluralCategory("de-AT", 1), QString("one"));
        QCOMPARE(Translator::pluralCategory("de-AT", 2), QString("other"));
        QCOMPARE(Translator::pluralCategory("not a language", 2), QString("other"));
        QCOMPARE(Translator::pluralCategory("", 1), QString("one"));
        QCOMPARE(Translator::pluralCategory("", -1), QString("one"));

        // The whole way, from a language file written by hand.
        World world;
        writeFile(world.languageFile(), "ru-ua\n");
        Translator translator(world.home.paths.catalogsDir, world.languageFile());
        QCOMPARE(translator.language(), QString("ru-UA"));
        QCOMPARE(translator.text("history"), QString("история"));
        QCOMPARE(translator.translate("Main", "%n operations", nullptr, 3), QString("%n операции"));
        QCOMPARE(translator.translate("Main", "%n operations", nullptr, 0), QString("%n операций"));
    }

    void theUsersOwnCatalogWinsAndIsFollowedLive() {
        World world;
        writeFile(world.languageFile(), "ru\n");
        Translator translator(world.home.paths.catalogsDir, world.languageFile());
        QCOMPARE(translator.text("history"), QString("история"));
        writeFile(world.home.paths.catalogsDir + "/ru.json", "{\"history\": \"журнал\"}");
        QTRY_COMPARE(translator.text("history"), QString("журнал"));
        writeFile(world.home.paths.catalogsDir + "/ru.json", "{\"history\": \"летопись\"}");
        QTRY_COMPARE(translator.text("history"), QString("летопись"));
    }

    // ---- The list ----

    void anEmptyFolderIsAnEmptyLoadedList() {
        World world;
        Background background(true);
        HistoryModel model(world.home.paths.historyDir, &background);
        QVERIFY(!model.loaded());
        model.reload();
        QVERIFY(model.loaded());
        QCOMPARE(model.count(), 0);
        QCOMPARE(model.currentRow(), -1);
        QVERIFY(model.current().isEmpty());
        QVERIFY(model.currentId().isEmpty());
        QVERIFY(!model.anyRunning());
    }

    void operationsAreListedNewestFirst() {
        World world;
        world.addThree();
        Background background(true);
        HistoryModel model(world.home.paths.historyDir, &background);
        model.reload();
        QCOMPARE(model.count(), 3);
        QCOMPARE(model.total(), 3);
        QCOMPARE(model.currentRow(), 0);
        const auto text = [&model](int row, int role) { return model.data(model.index(row), role).toString(); };
        QCOMPARE(text(0, HistoryModel::ActionRole), QString("Newest"));
        QCOMPARE(text(1, HistoryModel::ActionRole), QString("Middle"));
        QCOMPARE(text(2, HistoryModel::ActionRole), QString("Oldest"));
        QCOMPARE(text(0, HistoryModel::OutcomeRole), QString("pasted"));
        QCOMPARE(text(1, HistoryModel::OutcomeRole), QString("copied"));
        QCOMPARE(text(2, HistoryModel::OutcomeRole), QString("failed"));
        QCOMPARE(text(0, HistoryModel::FirstLineRole), QString("first source"));
        QCOMPARE(text(0, HistoryModel::TimeRole),
                 QLocale().toString(QDateTime::currentDateTime().addSecs(-600), "HH:mm"));
        QVERIFY(!text(0, HistoryModel::IdRole).isEmpty());
        QCOMPARE(model.roleNames().value(HistoryModel::OutcomeRole), QByteArray("outcome"));
    }

    void theSelectedOperationIsDescribedInFull() {
        World world;
        world.add(5, "Fix grammar", EntryStatus::Succeeded, DeliveryOutcome::Copied,
                  QString::fromUtf8("  \n\tпервая строка 😀\nвторая"), "the result");
        Background background(true);
        HistoryModel model(world.home.paths.historyDir, &background);
        model.reload();
        const QVariantMap current = model.current();
        QCOMPARE(current.value("action").toString(), QString("Fix grammar"));
        QCOMPARE(current.value("outcome").toString(), QString("copied"));
        QCOMPARE(current.value("model").toString(), QString("models/gemini-3.6-flash"));
        QCOMPARE(current.value("windowClass").toString(), QString("chromium"));
        QCOMPARE(current.value("result").toString(), QString("the result"));
        QCOMPARE(current.value("resultChars").toInt(), 10);
        // An emoji is one character, as a person counts.
        QCOMPARE(current.value("sourceChars").toInt(), codePointCount(current.value("source").toString()));
        QVERIFY(!current.value("running").toBool());
        QVERIFY(!current.value("time").toString().isEmpty());
        // The list shows the first line that has anything on it.
        QCOMPARE(model.data(model.index(0), HistoryModel::FirstLineRole).toString(),
                 QString::fromUtf8("первая строка 😀"));
    }

    void everyOutcomeHasItsWord() {
        HistoryEntry entry;
        entry.status = EntryStatus::Running;
        QCOMPARE(entryState(entry), QString("running"));
        entry.status = EntryStatus::Succeeded;
        QCOMPARE(entryState(entry), QString("done"));
        entry.delivery = DeliveryOutcome::PasteSent;
        QCOMPARE(entryState(entry), QString("pasted"));
        entry.delivery = DeliveryOutcome::Copied;
        QCOMPARE(entryState(entry), QString("copied"));
        entry.delivery = DeliveryOutcome::HistoryOnly;
        QCOMPARE(entryState(entry), QString("kept"));
        entry.status = EntryStatus::Failed;
        QCOMPARE(entryState(entry), QString("failed"));
        entry.status = EntryStatus::Cancelled;
        QCOMPARE(entryState(entry), QString("cancelled"));
        entry.status = EntryStatus::Interrupted;
        QCOMPARE(entryState(entry), QString("interrupted"));
    }

    void theSelectionMovesAndStopsAtTheEnds() {
        World world;
        world.addThree();
        Background background(true);
        HistoryModel model(world.home.paths.historyDir, &background);
        model.reload();
        model.move(1);
        QCOMPARE(model.currentRow(), 1);
        model.move(5);
        QCOMPARE(model.currentRow(), 2);
        model.move(-9);
        QCOMPARE(model.currentRow(), 0);
        model.last();
        QCOMPARE(model.currentRow(), 2);
        model.first();
        QCOMPARE(model.currentRow(), 0);
        model.setCurrentRow(77);
        QCOMPARE(model.currentRow(), 2);
    }

    void theSelectionStaysWithItsOperationWhenAnotherArrives() {
        World world;
        world.addThree();
        Background background(true);
        HistoryModel model(world.home.paths.historyDir, &background);
        model.reload();
        model.setCurrentRow(1);
        const QString selected = model.currentId();
        QSignalSpy inserted(&model, &QAbstractItemModel::rowsInserted);
        QSignalSpy reset(&model, &QAbstractItemModel::modelReset);

        world.add(1, "Just now", EntryStatus::Running);
        model.reload();
        QCOMPARE(model.count(), 4);
        QCOMPARE(inserted.count(), 1);
        QCOMPARE(inserted.at(0).at(1).toInt(), 0);
        QCOMPARE(reset.count(), 0);
        QCOMPARE(model.currentId(), selected);
        QCOMPARE(model.currentRow(), 2);
        QVERIFY(model.anyRunning());
    }

    void whenTheSelectedOperationGoesTheNextOneIsSelected() {
        World world;
        world.addThree();
        Background background(true);
        HistoryModel model(world.home.paths.historyDir, &background);
        model.reload();
        model.setCurrentRow(1);
        HistoryStore store(world.home.paths.historyDir, world.clock);
        QVERIFY(store.remove(model.currentId()).ok());
        QSignalSpy removed(&model, &QAbstractItemModel::rowsRemoved);
        model.reload();
        QCOMPARE(removed.count(), 1);
        QCOMPARE(model.count(), 2);
        QCOMPARE(model.currentRow(), 1);
        QCOMPARE(model.current().value("action").toString(), QString("Oldest"));
        // Deleting the last one moves the selection up.
        QVERIFY(store.remove(model.currentId()).ok());
        model.reload();
        QCOMPARE(model.currentRow(), 0);
        QVERIFY(store.remove(model.currentId()).ok());
        model.reload();
        QCOMPARE(model.currentRow(), -1);
        QVERIFY(model.current().isEmpty());
    }

    void aChangedFileUpdatesItsRowAndOnlyItIsReadAgain() {
        World world;
        world.addThree();
        HistoryEntry running = world.add(1, "Working", EntryStatus::Running);
        Background background(true);
        HistoryModel model(world.home.paths.historyDir, &background);
        model.reload();
        QCOMPARE(model.data(model.index(0), HistoryModel::OutcomeRole).toString(), QString("running"));

        const HistoryScan first = scanHistory(world.home.paths.historyDir, 1000, {});
        QCOMPARE(first.parsed.size(), 4);
        const HistoryScan unchanged = scanHistory(world.home.paths.historyDir, 1000, first.stamps);
        QCOMPARE(unchanged.names.size(), 4);
        QVERIFY(unchanged.parsed.isEmpty());

        // The run ends: its file is replaced.
        QTest::qWait(20);
        HistoryStore store(world.home.paths.historyDir, world.clock);
        running.status = EntryStatus::Succeeded;
        running.delivery = DeliveryOutcome::PasteSent;
        running.result = "now there is a result, which also makes the file longer";
        QVERIFY(store.save(running).ok());
        const HistoryScan after = scanHistory(world.home.paths.historyDir, 1000, first.stamps);
        QCOMPARE(after.parsed.size(), 1);

        QSignalSpy changed(&model, &QAbstractItemModel::dataChanged);
        model.reload();
        QCOMPARE(changed.count(), 1);
        QCOMPARE(model.count(), 4);
        QCOMPARE(model.data(model.index(0), HistoryModel::OutcomeRole).toString(), QString("pasted"));
        QVERIFY(!model.anyRunning());
        QCOMPARE(model.current().value("result").toString(), running.result);
    }

    void theListIsNotToldItsRowChangedWhenItDidNot() {
        World world;
        world.addThree();
        HistoryEntry running = world.add(1, "Working", EntryStatus::Running);
        Background background(true);
        HistoryModel model(world.home.paths.historyDir, &background);
        model.reload();
        model.setCurrentRow(2);
        QSignalSpy rowChanged(&model, &HistoryModel::currentRowChanged);
        QSignalSpy currentChanged(&model, &HistoryModel::currentChanged);

        // Nothing changed at all, then another operation's file changed: the
        // selected one is the same, and neither the list nor the panes are
        // told otherwise (they would scroll back if they were).
        model.reload();
        QTest::qWait(20);
        HistoryStore store(world.home.paths.historyDir, world.clock);
        running.result = "an answer arrived for the running one, and this makes its file longer";
        QVERIFY(store.save(running).ok());
        model.reload();
        QCOMPARE(rowChanged.count(), 0);
        QCOMPARE(currentChanged.count(), 0);

        // The selected operation's own file changed: its text did, its row did not.
        const QString selected = model.currentId();
        std::optional<HistoryEntry> entry = model.entry(selected);
        QVERIFY(entry.has_value());
        QTest::qWait(20);
        entry->result = "the selected operation got a different result, longer than before";
        QVERIFY(store.save(*entry).ok());
        model.reload();
        QCOMPARE(rowChanged.count(), 0);
        QCOMPARE(currentChanged.count(), 1);

        // A new operation above it moves its row, and that is said once.
        world.add(0, "Newer", EntryStatus::Running);
        model.reload();
        QCOMPARE(model.currentId(), selected);
        QCOMPARE(rowChanged.count(), 1);
    }

    void aLookThatAddsRemovesAndChangesAtOnceLeavesAConsistentList() {
        World world;
        Background background(true);
        HistoryModel model(world.home.paths.historyDir, &background);
        const QAbstractItemModelTester tester(&model, QAbstractItemModelTester::FailureReportingMode::QtTest);
        HistoryStore store(world.home.paths.historyDir, world.clock);
        QList<HistoryEntry> entries;
        for (int index = 0; index < 8; ++index)
            entries << world.add(100 - index * 10, QString("Action %1").arg(index), EntryStatus::Cancelled);
        model.reload();
        QCOMPARE(model.count(), 8);
        model.setCurrentRow(3);   // "Action 4"
        const QString selected = model.currentId();

        // Between two looks: the oldest two and the newest go, three arrive
        // (one older than everything, two newer), and two change.
        QTest::qWait(20);
        QVERIFY(store.remove(entries.at(0).id).ok());
        QVERIFY(store.remove(entries.at(1).id).ok());
        QVERIFY(store.remove(entries.at(7).id).ok());
        world.add(500, "Ancient", EntryStatus::Failed);
        world.add(5, "Recent", EntryStatus::Running);
        world.add(1, "Latest", EntryStatus::Running);
        entries[4].result = "changed, and longer than it was before the change";
        entries[2].errorMessage = "now with an error that was not there before";
        QVERIFY(store.save(entries[4]).ok());
        QVERIFY(store.save(entries[2]).ok());
        model.reload();

        QStringList actions;
        for (int row = 0; row < model.count(); ++row)
            actions << model.data(model.index(row), HistoryModel::ActionRole).toString();
        QCOMPARE(actions, (QStringList{"Latest", "Recent", "Action 6", "Action 5", "Action 4", "Action 3", "Action 2",
                                       "Ancient"}));
        QCOMPARE(model.currentId(), selected);
        QCOMPARE(model.current().value("result").toString(), entries.at(4).result);
        QCOMPARE(model.data(model.index(6), HistoryModel::ErrorRole).toString(), entries.at(2).errorMessage);
        QVERIFY(model.anyRunning());
    }

    void theRolesCarryMoreThanTheBuiltInListShows() {
        World world;
        const HistoryEntry first = world.add(3, "Fix grammar", EntryStatus::Failed, std::nullopt, "the source",
                                             "half an\nanswer", "HTTP 500: Internal error.");
        world.add(1, "Fix grammar", EntryStatus::Running, std::nullopt, "the source", {}, {}, first.id);
        Background background(true);
        HistoryModel model(world.home.paths.historyDir, &background);
        model.setFormats("HH:mm", "d MMM", "yyyy");
        model.reload();
        const auto value = [&model](int row, int role) { return model.data(model.index(row), role); };
        QCOMPARE(value(1, HistoryModel::WindowClassRole).toString(), QString("chromium"));
        QCOMPARE(value(1, HistoryModel::ModelRole).toString(), QString("models/gemini-3.6-flash"));
        QCOMPARE(value(1, HistoryModel::ErrorRole).toString(), QString("HTTP 500: Internal error."));
        QCOMPARE(value(1, HistoryModel::ResultLineRole).toString(), QString("half an"));
        QVERIFY(!value(1, HistoryModel::RunningRole).toBool());
        QVERIFY(!value(1, HistoryModel::RetryRole).toBool());
        QVERIFY(value(0, HistoryModel::RunningRole).toBool());
        QVERIFY(value(0, HistoryModel::RetryRole).toBool());
        QCOMPARE(value(0, HistoryModel::CreatedRole).toDateTime().date(), QDate::currentDate());
        for (const char *name : {"created", "windowClass", "model", "error", "resultLine", "running", "isRetry"})
            QVERIFY2(model.roleNames().values().contains(QByteArray(name)), name);
        // The selected operation's time is written the way detail_format says.
        QCOMPARE(model.current().value("time").toString(), QString::number(QDate::currentDate().year()));
        QCOMPARE(model.current().value("retryOf").toString(), first.id);
        QCOMPARE(model.current().value("created").toDateTime().date(), QDate::currentDate());
        QCOMPARE(model.rowOfRetry(first.id), 0);
        QCOMPARE(model.rowOfRetry("no-such-id"), -1);
    }

    void aFileThatIsNotAnOrdinaryOneIsNeverOpened() {
        World world;
        world.addThree();
        QVERIFY(QFile::link("/dev/zero", world.home.paths.historyDir + "/29991231T000000000Z-zero.json"));
        QElapsedTimer timer;
        timer.start();
        const HistoryScan scan = scanHistory(world.home.paths.historyDir, 1000, {});
        QVERIFY(timer.elapsed() < 2000);
        QCOMPARE(scan.parsed.size(), 3);
    }

    void onlyTheNewestAreListedAndTheRestAreCounted() {
        World world;
        for (int index = 0; index < 12; ++index)
            world.add(index + 1, QString("Action %1").arg(index), EntryStatus::Cancelled);
        Background background(true);
        HistoryModel model(world.home.paths.historyDir, &background);
        model.setLimit(10);
        model.reload();
        QCOMPARE(model.count(), 10);
        QCOMPARE(model.total(), 12);
        QCOMPARE(model.data(model.index(0), HistoryModel::ActionRole).toString(), QString("Action 0"));
        QCOMPARE(model.data(model.index(9), HistoryModel::ActionRole).toString(), QString("Action 9"));
        model.setLimit(11);
        QCOMPARE(model.count(), 11);
    }

    void filesThatAreNotEntriesAreNotListed() {
        World world;
        world.addThree();
        writeFile(world.home.paths.historyDir + "/29991231T000000000Z-broken.json", "{\"id\": ");
        writeFile(world.home.paths.historyDir + "/29991231T000000001Z-list.json", "[1, 2]");
        writeFile(world.home.paths.historyDir + "/notes.txt", "not an entry");
        Background background(true);
        HistoryModel model(world.home.paths.historyDir, &background);
        model.reload();
        QCOMPARE(model.count(), 3);
        QCOMPARE(model.data(model.index(0), HistoryModel::ActionRole).toString(), QString("Newest"));
    }

    void olderOperationsShowTheirDay() {
        World world;
        world.add(60 * 24 * 3, "Days ago", EntryStatus::Cancelled);
        Background background(true);
        HistoryModel model(world.home.paths.historyDir, &background);
        model.setFormats("HH:mm:ss", "dd.MM", "d MMMM yyyy");
        model.reload();
        QCOMPARE(model.data(model.index(0), HistoryModel::TimeRole).toString(),
                 QLocale().toString(QDateTime::currentDateTime().addDays(-3), "dd.MM"));
    }

    void whenTheDayChangesTheTimesAreWrittenAgain() {
        World world;
        world.add(1, "A minute ago", EntryStatus::Cancelled);
        Background background(true);
        HistoryModel model(world.home.paths.historyDir, &background);
        QDate day = QDate::currentDate();
        model.setToday([&day] { return day; });
        model.reload();
        const auto time = [&model] { return model.data(model.index(0), HistoryModel::TimeRole).toString(); };
        const QDateTime created = QDateTime::currentDateTime().addSecs(-60);
        // Written just before midnight, the entry's own day may already be yesterday.
        day = created.date();
        QCOMPARE(time(), QLocale().toString(created, "HH:mm"));

        QSignalSpy changed(&model, &QAbstractItemModel::dataChanged);
        model.checkDay();
        QCOMPARE(changed.count(), 0);
        // The machine slept through midnight; no timer fired on time. The
        // next look at the day, whoever asks, puts the times right.
        day = day.addDays(1);
        model.checkDay();
        QCOMPARE(changed.count(), 1);
        QCOMPARE(changed.at(0).at(2).value<QList<int>>(), QList<int>{HistoryModel::TimeRole});
        QCOMPARE(time(), QLocale().toString(created, "d MMM"));
        model.checkDay();
        QCOMPARE(changed.count(), 1);
        // A look at the folder asks too.
        day = day.addDays(1);
        model.reload();
        QCOMPARE(changed.count(), 2);
    }

    void aNewOperationShowsByItselfThroughTheWatcherAndTheThreads() {
        World world;
        world.addThree();
        Background background(false);
        HistoryModel model(world.home.paths.historyDir, &background);
        model.reload();
        QTRY_VERIFY(model.loaded());
        QCOMPARE(model.count(), 3);
        world.add(1, "Arrived", EntryStatus::Running);
        QTRY_COMPARE(model.count(), 4);
        QCOMPARE(model.data(model.index(0), HistoryModel::ActionRole).toString(), QString("Arrived"));
    }

    void theFirstOperationEverShowsThoughTheFolderDidNotExist() {
        World world;
        Background background(false);
        HistoryModel model(world.home.paths.historyDir, &background);
        model.reload();
        QTRY_VERIFY(model.loaded());
        QCOMPARE(model.count(), 0);
        world.add(1, "First ever", EntryStatus::Running);
        QTRY_COMPARE(model.count(), 1);
    }

    // ---- What the window does ----

    void theKeyStateSaysWhereTheKeyComesFrom() {
        {
            World world;
            WindowApp app(world.options());
            QCOMPARE(app.backend().keyState(), QString("missing"));
            QVERIFY(app.backend().keyError().isEmpty());
            QCOMPARE(app.backend().keyModels(), -1);
            QVERIFY(!app.backend().keyBusy());
        }
        {
            World world;
            world.services->found = SecretLookup{SecretLookup::Source::Keyring, apiKey, std::nullopt};
            WindowApp app(world.options());
            QCOMPARE(app.backend().keyState(), QString("keyring"));
        }
        {
            World world;
            world.services->found = SecretLookup{SecretLookup::Source::Environment, apiKey, std::nullopt};
            WindowApp app(world.options());
            QCOMPARE(app.backend().keyState(), QString("environment"));
        }
        {
            World world;
            world.services->found.error = Error{ErrorCode::Keyring, "The keyring did not answer.", "timeout"};
            WindowApp app(world.options());
            QCOMPARE(app.backend().keyState(), QString("unavailable"));
            QCOMPARE(app.backend().keyError(), QString("The keyring did not answer."));
        }
    }

    void aTypedKeyIsStoredTestedAndNeverShown() {
        World world;
        WindowApp app(world.options());
        Backend &backend = app.backend();
        backend.saveKey("  " + apiKey + " \n");
        QCOMPARE(world.services->storedKeys, QStringList{apiKey});
        QCOMPARE(world.services->testedKeys, QStringList{apiKey});
        QCOMPARE(backend.keyState(), QString("keyring"));
        QCOMPARE(backend.keyModels(), 3);
        QVERIFY(backend.keyError().isEmpty());
        QVERIFY(!backend.keyBusy());
        QCOMPARE(backend.notice(), QString("The key works"));
        QVERIFY(!backend.noticeIsError());
        for (const QString &text : QStringList{backend.notice(), backend.keyError(), backend.problems().join(' ')})
            QVERIFY(!text.contains(apiKey));
    }

    void anEmptyKeyIsNotStored() {
        World world;
        WindowApp app(world.options());
        app.backend().saveKey("   \n");
        QVERIFY(world.services->storedKeys.isEmpty());
        QCOMPARE(app.backend().notice(), QString("No key was entered"));
        QCOMPARE(app.backend().keyState(), QString("missing"));
    }

    void aKeyThatFailsItsTestSaysWhy() {
        World world;
        world.services->models = Error{ErrorCode::Http, "HTTP 400: API key not valid.", "400"};
        WindowApp app(world.options());
        app.backend().saveKey(apiKey);
        QCOMPARE(app.backend().keyState(), QString("keyring"));
        QCOMPARE(app.backend().keyError(), QString("HTTP 400: API key not valid."));
        QCOMPARE(app.backend().keyModels(), -1);
        QVERIFY(app.backend().noticeIsError());
        QVERIFY(!app.backend().keyBusy());
        // The whole reason is one of the lasting lines, where it is not cut.
        QCOMPARE(app.backend().problems(), QStringList{"HTTP 400: API key not valid."});
        // A test that passes takes it away again.
        world.services->models = QStringList{"models/a"};
        app.backend().checkKey();
        QVERIFY(app.backend().problems().isEmpty());
    }

    void aKeyringThatRefusesTheKeySaysSo() {
        World world;
        world.services->storeResult = Error{ErrorCode::Keyring, "The keyring did not answer.", {}};
        WindowApp app(world.options());
        app.backend().saveKey(apiKey);
        QVERIFY(world.services->testedKeys.isEmpty());
        QCOMPARE(app.backend().notice(), QString("The keyring did not answer."));
        QVERIFY(app.backend().noticeIsError());
        QCOMPARE(app.backend().keyState(), QString("missing"));
        QVERIFY(!app.backend().keyBusy());
    }

    void withTheVariableSetASavedKeyIsNotReportedAsWorking() {
        World world;
        world.services->found = SecretLookup{SecretLookup::Source::Environment, "from-the-environment", std::nullopt};
        WindowApp app(world.options());
        app.backend().saveKey(apiKey);
        QCOMPARE(world.services->storedKeys, QStringList{apiKey});
        // The key in use is the variable's. Testing it now would end in "The
        // key works" about a key the user did not type.
        QVERIFY(world.services->testedKeys.isEmpty());
        QCOMPARE(app.backend().keyState(), QString("environment"));
        QCOMPARE(app.backend().keyModels(), -1);
        QVERIFY(!app.backend().keyBusy());
        QCOMPARE(app.backend().notice(), QString("Saved — but GEMINI_API_KEY is set and is used instead"));
        // Asked for outright, the test is of the key in use.
        app.backend().checkKey();
        QCOMPARE(world.services->testedKeys, QStringList{"from-the-environment"});
        QCOMPARE(app.backend().keyModels(), 3);
    }

    void aSlowLookupDoesNotOverwriteWhatASaveFoundOut() {
        World world;
        auto gated = std::make_shared<GatedServices>();
        WindowOptions options = world.options(false);
        options.services = gated;
        {
            WindowApp app(options);
            // Whatever happens below, the waiting lookup is let go before the
            // window is taken down, which waits for work that is running.
            const auto letGo = qScopeGuard([&gated] { gated->gate.release(2); });
            Backend &backend = app.backend();
            // The lookup of the opening window waits, as for a locked keyring.
            QCOMPARE(backend.keyState(), QString("checking"));
            QVERIFY(!backend.keyBusy());
            backend.saveKey(apiKey);
            QVERIFY(backend.keyBusy());
            QTRY_COMPARE(backend.keyModels(), 2);
            QCOMPARE(backend.keyState(), QString("keyring"));
            QVERIFY(!backend.keyBusy());

            // Now the first lookup answers, with what was true before the save.
            gated->gate.release();
            QTest::qWait(150);
            QCOMPARE(backend.keyState(), QString("keyring"));
            QCOMPARE(backend.keyModels(), 2);
            QVERIFY(!backend.keyBusy());
        }
    }

    void aKeyringThatWaitsHoldsUpNeitherTheListNorACopyAndIsAskedOnce() {
        World world;
        world.addThree();
        auto gated = std::make_shared<GatedServices>();
        WindowOptions options = world.options(false);
        options.services = gated;
        WindowApp app(options);
        const auto letGo = qScopeGuard([&gated] { gated->gate.release(4); });
        Backend &backend = app.backend();

        // The keyring waits to be unlocked. The list and a copy do not wait with it.
        QTRY_COMPARE(app.history().count(), 3);
        backend.copyResult();
        QTRY_COMPARE(backend.notice(), QString("Result copied"));
        QCOMPARE(gated->copies.load(), 1);

        // Asked again and again meanwhile (F5), the keyring is not asked
        // again: one lookup is waiting, and a second would wait beside it.
        backend.reload();
        backend.reload();
        QTest::qWait(100);
        {
            const QMutexLocker locker(&gated->mutex);
            QCOMPARE(gated->lookups, 1);
        }
        QCOMPARE(backend.keyState(), QString("checking"));

        // Unlocked: the answer that waited is not trusted, a fresh one is.
        gated->gate.release();
        QTRY_COMPARE(backend.keyState(), QString("missing"));
        const QMutexLocker locker(&gated->mutex);
        QCOMPARE(gated->lookups, 2);
    }

    void twoWaitsForTheKeyringStillLeaveTheListAndACopyFree() {
        // The opening lookup waits for a locked keyring, and a save typed
        // meanwhile waits for it too: everything that may wait is waiting.
        // The list and a copy have threads of their own and go on.
        World world;
        world.addThree();
        auto gated = std::make_shared<GatedServices>();
        gated->gateStore = true;
        WindowOptions options = world.options(false);
        options.services = gated;
        WindowApp app(options);
        const auto letGo = qScopeGuard([&gated] {
            gated->gate.release(4);
            gated->storeGate.release(4);
        });
        Backend &backend = app.backend();
        QTRY_COMPARE(app.history().count(), 3);
        backend.saveKey(apiKey);
        QVERIFY(backend.keyBusy());
        QTest::qWait(100);

        world.add(0, "Arrived meanwhile", EntryStatus::Running);
        QTRY_COMPARE(app.history().count(), 4);
        backend.copyResult();
        QTRY_COMPARE(gated->copies.load(), 1);
        QCOMPARE(backend.notice(), QString("Result copied"));
        // And both are still waiting.
        QVERIFY(backend.keyBusy());
        const QMutexLocker locker(&gated->mutex);
        QCOMPARE(gated->lookups, 1);
        QVERIFY(gated->stored.isEmpty());
    }

    void lookingAgainKeepsWhatTheLastTestFoundForTheSameKey() {
        World world;
        world.services->found = SecretLookup{SecretLookup::Source::Keyring, apiKey, std::nullopt};
        world.services->models = Error{ErrorCode::Http, "HTTP 400: API key not valid.", "400"};
        WindowApp app(world.options());
        Backend &backend = app.backend();
        backend.checkKey();
        QCOMPARE(backend.keyError(), QString("HTTP 400: API key not valid."));

        // F5 looks the key up again and does not test it: the key is the
        // same one, so it is still a key that failed its test.
        backend.reload();
        QCOMPARE(backend.keyState(), QString("keyring"));
        QCOMPARE(backend.keyError(), QString("HTTP 400: API key not valid."));
        QCOMPARE(backend.problems(), QStringList{"HTTP 400: API key not valid."});
        QCOMPARE(world.services->testedKeys.size(), 1);

        // Another key in the keyring (saved by `fixer key set`, say) is
        // another matter: nothing is known about it yet.
        world.services->found = SecretLookup{SecretLookup::Source::Keyring, apiKey + "-new", std::nullopt};
        backend.reload();
        QVERIFY(backend.keyError().isEmpty());
        QCOMPARE(backend.keyModels(), -1);

        // A test that passed is remembered the same way.
        world.services->models = QStringList{"models/a", "models/b"};
        backend.checkKey();
        QCOMPARE(backend.keyModels(), 2);
        backend.reload();
        QCOMPARE(backend.keyModels(), 2);
        // The key itself is kept nowhere in what the window shows.
        QVERIFY(!backend.problems().join(' ').contains(apiKey));
    }

    void testingWithoutAKeySaysThereIsNone() {
        World world;
        WindowApp app(world.options());
        app.backend().checkKey();
        QVERIFY(world.services->testedKeys.isEmpty());
        QCOMPARE(app.backend().notice(), QString("There is no key to test yet"));
        world.services->found = SecretLookup{SecretLookup::Source::Keyring, apiKey, std::nullopt};
        app.backend().checkKey();
        QCOMPARE(world.services->testedKeys, QStringList{apiKey});
        QCOMPARE(app.backend().keyModels(), 3);
    }

    void copyingTakesTheSelectedOperationsText() {
        World world;
        world.addThree();
        WindowApp app(world.options());
        Backend &backend = app.backend();
        backend.copyResult();
        QCOMPARE(world.services->copied, QList<QByteArray>{"first result"});
        QCOMPARE(backend.notice(), QString("Result copied"));
        backend.copySource();
        QCOMPARE(world.services->copied.last(), QByteArray("first source"));
        QCOMPARE(backend.notice(), QString("Source copied"));
        backend.copyText("a piece");
        QCOMPARE(world.services->copied.last(), QByteArray("a piece"));
        const int notices = backend.noticeSerial();
        backend.copyText(QString());
        QCOMPARE(backend.noticeSerial(), notices);

        // The failed one has no result to copy.
        app.history().last();
        backend.copyResult();
        QCOMPARE(world.services->copied.size(), 3);
        QCOMPARE(backend.notice(), QString("This operation has no result"));
    }

    void withoutWlCopyTheWindowsOwnClipboardIsUsed() {
        World world;
        world.addThree();
        world.services->copyResult = Error{ErrorCode::Clipboard, "wl-copy could not be run.", {}};
        WindowApp app(world.options());
        app.backend().copyResult();
        QCOMPARE(QGuiApplication::clipboard()->text(), QString("first result"));
        QCOMPARE(app.backend().notice(), QString("Result copied"));
        QVERIFY(!app.backend().noticeIsError());
    }

    void againStartsFixerRetryAndFollowsTheOperationItStarts() {
        World world;
        world.addThree();
        WindowApp app(world.options());
        app.history().setCurrentRow(1);
        const QString id = app.history().currentId();
        // An earlier repetition of the same operation is already in the list.
        world.add(5, "Middle", EntryStatus::Succeeded, DeliveryOutcome::Copied, "second source", "old", {}, id);
        app.history().reload();
        QCOMPARE(app.history().currentId(), id);

        app.backend().retry();
        QCOMPARE(world.services->started.size(), 1);
        QCOMPARE(world.services->started.at(0).first, QString("/usr/bin/fixer"));
        QCOMPARE(world.services->started.at(0).second, (QStringList{"retry", id}));
        QVERIFY(!app.backend().noticeIsError());
        // Neither the earlier repetition nor an unrelated run that happens to
        // finish now is the one that was asked for.
        QCOMPARE(app.history().currentId(), id);
        world.add(0, "A hotkey run", EntryStatus::Running);
        app.history().reload();
        QCOMPARE(app.history().currentId(), id);

        // The retry writes an entry of its own that names the one it repeats.
        world.add(-1, "Middle", EntryStatus::Running, std::nullopt, "second source", {}, {}, id);
        app.history().reload();
        QCOMPARE(app.history().currentRow(), 0);
        QVERIFY(app.history().current().value("isRetry").toBool());
        QVERIFY(app.history().current().value("running").toBool());
        const QString followed = app.history().currentId();

        // Later arrivals, another repetition included, no longer move the selection.
        world.add(-2, "Middle", EntryStatus::Running, std::nullopt, "second source", {}, {}, id);
        app.history().reload();
        QCOMPARE(app.history().currentId(), followed);
    }

    void theRepetitionIsFollowedEvenWhenTheListIsFull() {
        World world;
        writeFile(world.home.paths.windowConfigFile, "{\"history_limit\": 10}");
        for (int index = 0; index < 12; ++index)
            world.add(index + 1, QString("Action %1").arg(index), EntryStatus::Cancelled);
        WindowApp app(world.options());
        QCOMPARE(app.history().count(), 10);
        app.history().setCurrentRow(4);
        const QString id = app.history().currentId();
        app.backend().retry();
        world.add(0, "Action 4", EntryStatus::Running, std::nullopt, "source text", {}, {}, id);
        app.history().reload();
        // The list did not grow, and the repetition is selected all the same.
        QCOMPARE(app.history().count(), 10);
        QCOMPARE(app.history().currentRow(), 0);
        QCOMPARE(app.history().current().value("retryOf").toString(), id);
    }

    void anIdThatIsNotOneIsNeverHandedToAProgram() {
        World world;
        HistoryEntry odd = world.add(5, "Odd", EntryStatus::Cancelled);
        // An entry file somebody else wrote, with an id that is an option.
        const QString folder = world.home.paths.historyDir;
        const QString name = QDir(folder).entryList({"*.json"}, QDir::Files).first();
        QFile file(folder + '/' + name);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QByteArray json = file.readAll();
        file.close();
        json.replace(odd.id.toUtf8(), "--json");
        QVERIFY(file.remove());
        writeFile(folder + "/20200101T000000000Z---json.json", json);

        WindowApp app(world.options());
        QCOMPARE(app.history().count(), 1);
        QCOMPARE(app.history().currentId(), QString("--json"));
        app.backend().retry();
        QVERIFY(world.services->started.isEmpty());
        QVERIFY(app.backend().noticeIsError());
    }

    void withoutTheFixerProgramAgainSaysSo() {
        World world;
        world.addThree();
        WindowOptions options = world.options();
        options.fixerProgram.clear();
        WindowApp app(options);
        app.backend().retry();
        QVERIFY(world.services->started.isEmpty());
        QCOMPARE(app.backend().notice(), QString("The fixer program was not found"));
        QVERIFY(app.backend().noticeIsError());
    }

    void deletingRemovesTheOperationThatWasAskedAboutAndARunningOneIsKept() {
        World world;
        world.addThree();
        world.add(1, "Working", EntryStatus::Running);
        WindowApp app(world.options());
        Backend &backend = app.backend();
        QVERIFY(!backend.canRemove());
        backend.remove(app.history().currentId());
        QCOMPARE(app.history().count(), 4);
        QVERIFY(backend.notice().contains("running operation"));

        app.history().setCurrentRow(1);
        QVERIFY(backend.canRemove());
        const QString asked = app.history().currentId();
        // The selection moves on before the answer comes. What is deleted is
        // the operation the question was about, not the one selected now.
        app.history().setCurrentRow(3);
        const QString selected = app.history().currentId();
        backend.remove(asked);
        QCOMPARE(app.history().count(), 3);
        QCOMPARE(backend.notice(), QString("Deleted"));
        QVERIFY(!app.history().entry(asked));
        QCOMPARE(app.history().currentId(), selected);
        QCOMPARE(QDir(world.home.paths.historyDir).entryList({"*.json"}, QDir::Files).size(), 3);

        // An operation that is gone is not replaced by its neighbour.
        backend.remove(asked);
        QCOMPARE(backend.notice(), QString("That operation is no longer in the list"));
        QCOMPARE(app.history().count(), 3);
        backend.remove(QString());
        QCOMPARE(app.history().count(), 3);
    }

    void stoppingSaysWhetherAnythingWasRunning() {
        World world;
        WindowApp app(world.options());
        app.backend().cancelRun();
        QCOMPARE(app.backend().notice(), QString("Nothing is running"));
        world.services->cancelResult = true;
        app.backend().cancelRun();
        QCOMPARE(app.backend().notice(), QString("Stopping the run"));
        world.services->cancelResult = Error{ErrorCode::Internal, "The run could not be signalled.", {}};
        app.backend().cancelRun();
        QCOMPARE(app.backend().notice(), QString("The run could not be signalled."));
        QVERIFY(app.backend().noticeIsError());
    }

    void historyIsPutRightWhenTheWindowOpensAndWhileARunIsListed() {
        World world;
        world.add(1, "Working", EntryStatus::Running);
        WindowApp app(world.options());
        QCOMPARE(world.services->tidied, 1);
        app.backend().reload();
        QCOMPARE(world.services->tidied, 2);
        QCOMPARE(app.backend().notice(), QString("Read again"));
    }

    void theActionsAreCounted() {
        World world;
        writeFile(world.home.paths.actionsDir + "/one.txt", "Fix this: {text}");
        writeFile(world.home.paths.actionsDir + "/two.txt", "---\nenabled: false\n---\nShorten this: {text}");
        writeFile(world.home.paths.actionsDir + "/bad.txt", "---\noutput: sideways\n---\n{text}");
        WindowApp app(world.options());
        QCOMPARE(app.backend().actionCount(), 2);
        QCOMPARE(app.backend().enabledActionCount(), 1);
        QCOMPARE(app.backend().actionProblemCount(), 1);
    }

    void openingTheActionsFolderMakesItWithTheFirstAction() {
        World world;
        WindowApp app(world.options());
        QCOMPARE(app.backend().actionCount(), 0);
        app.backend().openActionsFolder();
        QVERIFY(QFileInfo::exists(world.home.paths.actionsDir + "/fix-grammar.txt"));
        QCOMPARE(app.backend().actionCount(), 1);
        QCOMPARE(world.services->started.size(), 1);
        QCOMPARE(world.services->started.at(0).first, QString("xdg-open"));
        QCOMPARE(world.services->started.at(0).second, QStringList{world.home.paths.actionsDir});
        app.backend().openConfigFolder();
        QCOMPARE(world.services->started.at(1).second, QStringList{world.home.paths.configDir});
        world.services->startResult = false;
        app.backend().openConfigFolder();
        QVERIFY(app.backend().noticeIsError());
    }

    void theKeysComeFromWindowJson() {
        World world;
        writeFile(world.home.paths.windowConfigFile,
                  "{\n  // vim keys only\n  \"key_next\": [\"N\"],\n  \"key_quit\": [],\n"
                  "  \"key_help\": [\"F1\", \"NoSuchKey\"],\n  \"colour\": 1,\n}");
        WindowApp app(world.options());
        Backend &backend = app.backend();
        QCOMPARE(backend.keys().value("next").toStringList(), QStringList{"N"});
        QVERIFY(backend.keys().value("quit").toStringList().isEmpty());
        QCOMPARE(backend.keys().value("help").toStringList(), QStringList{"F1"});
        QCOMPARE(backend.keys().value("previous").toStringList(), (QStringList{"K", "Up"}));
        QCOMPARE(backend.keyLabel("next"), QString("n"));
        QVERIFY(backend.keyLabel("quit").isEmpty());
        QCOMPARE(backend.keyLabel("last"), QString("G"));
        const QString problems = backend.problems().join('\n');
        QVERIFY2(problems.contains("key_help") && problems.contains("NoSuchKey"), qPrintable(problems));
        QVERIFY2(problems.contains("unknown keys: colour"), qPrintable(problems));
        QCOMPARE(backend.commands().size(), WindowConfig::commands().size());
        QCOMPARE(backend.commands().at(0).toMap().value("keys").toString(), QString("n"));
    }

    void noKeyEverBelongsToTwoCommandsAndWhatWasNotGivenIsSaid() {
        World world;
        writeFile(world.home.paths.windowConfigFile,
                  "{\"key_copy_result\": [\"S\"], \"key_retry\": [\"R\"], \"key_reload\": [\"R\", \"Escape\"], "
                  "\"key_quit\": [\"Ctrl+C\", \"Q\", \"Q\"], \"key_cancel_run\": [\"Del\"]}");
        WindowApp app(world.options());
        Backend &backend = app.backend();
        const auto keys = [&backend](const char *command) { return backend.keys().value(command).toStringList(); };
        // What the user set wins over a default: S is copy_result's now.
        QCOMPARE(keys("copy_result"), QStringList{"S"});
        QVERIFY(keys("copy_source").isEmpty());
        // Of two commands the user gave one key, the first keeps it.
        QCOMPARE(keys("retry"), QStringList{"R"});
        QVERIFY(keys("reload").isEmpty());
        // Esc and Ctrl+C are not settings.
        QCOMPARE(keys("quit"), QStringList{"Q"});
        // "Del" and "Delete" are one key: delete keeps only D.
        QCOMPARE(keys("cancel_run"), QStringList{"Del"});
        QCOMPARE(keys("delete"), QStringList{"D"});

        const QStringList problems = backend.problems();
        const auto said = [&problems](const QString &sentence) { return problems.contains(sentence); };
        QVERIFY2(said("window.json: key_copy_result takes S, which key_copy_source had; give key_copy_source another "
                      "key, or [] to say it needs none."),
                 qPrintable(problems.join('\n')));
        QVERIFY(said("window.json: key_reload cannot use R: key_retry already has it."));
        QVERIFY(said("window.json: key_reload cannot use Escape: Esc always leaves a question, the key prompt and the "
                     "keys."));
        QVERIFY(said("window.json: key_quit cannot use Ctrl+C: it always copies the text selected with the mouse."));
        QVERIFY(said("window.json: key_cancel_run takes Del, which key_delete had; give key_delete another key, or [] "
                     "to say it needs none."));
        QCOMPARE(problems.size(), 5);

        // The point of it all: across every command no key appears twice.
        QSet<QString> seen;
        for (const WindowCommand &command : WindowConfig::commands()) {
            for (const QString &sequence : keys(qPrintable(command.name))) {
                const QString key = QKeySequence::fromString(sequence, QKeySequence::PortableText)
                                        .toString(QKeySequence::PortableText);
                QVERIFY2(!seen.contains(key), qPrintable(key));
                seen.insert(key);
            }
        }
        QVERIFY(!seen.contains("Esc"));
        QVERIFY(!seen.contains("Ctrl+C"));
    }

    void aKeyThatBeginsWithAnotherKeyIsNotGivenEither() {
        // Qt acts on "G" the moment it is pressed, so "G, C" could never be reached.
        World world;
        writeFile(world.home.paths.windowConfigFile,
                  "{\"key_open_config\": [\"G, C\", \"E\"], \"key_quit\": [\"Esc, Q\", \"Q\"]}");
        WindowApp app(world.options());
        Backend &backend = app.backend();
        QCOMPARE(backend.keys().value("open_config").toStringList(), (QStringList{"G, C", "E"}));
        QCOMPARE(backend.keys().value("quit").toStringList(), QStringList{"Q"});
        // The user's "G, C" comes first, so it is first's default "G" that goes.
        QCOMPARE(backend.keys().value("first").toStringList(), QStringList{"Home"});
        const QStringList problems = backend.problems();
        QVERIFY2(problems.contains("window.json: key_open_config takes G, C, which gets in the way of G; give "
                                   "key_first another key, or [] to say it needs none."),
                 qPrintable(problems.join('\n')));
        QVERIFY(problems.contains("window.json: key_quit cannot use Esc, Q: Esc always leaves a question, the key "
                                  "prompt and the keys."));
        QCOMPARE(problems.size(), 2);

        // Two keys the user set themselves: the first command keeps its own.
        writeFile(world.home.paths.windowConfigFile, "{\"key_first\": [\"G\"], \"key_open_config\": [\"G, C\"]}");
        backend.reload();
        QCOMPARE(backend.keys().value("first").toStringList(), QStringList{"G"});
        QVERIFY(backend.keys().value("open_config").toStringList().isEmpty());
        QVERIFY2(backend.problems().contains("window.json: key_open_config cannot use G, C: it gets in the way of G, "
                                            "the key of key_first."),
                 qPrintable(backend.problems().join('\n')));

        // A command's own keys can get in each other's way as well, and that
        // is said too: the plain G the user wrote would wait for a second key.
        writeFile(world.home.paths.windowConfigFile, "{\"key_first\": [\"G, G\", \"G\", \"G, G\"]}");
        backend.reload();
        QCOMPARE(backend.keys().value("first").toStringList(), QStringList{"G, G"});
        QCOMPARE(backend.problems(),
                 QStringList{"window.json: key_first cannot use G: it gets in the way of G, G, another key of "
                             "key_first."});

        // A sequence of its own is fine: "g g" for the newest, as in vim.
        writeFile(world.home.paths.windowConfigFile, "{\"key_first\": [\"G, G\"]}");
        backend.reload();
        QCOMPARE(backend.keys().value("first").toStringList(), QStringList{"G, G"});
        QVERIFY2(backend.problems().isEmpty(), qPrintable(backend.problems().join('\n')));
    }

    void sayingThatACommandNeedsNoKeySilencesTheLine() {
        World world;
        writeFile(world.home.paths.windowConfigFile, "{\"key_copy_result\": [\"S\"], \"key_copy_source\": []}");
        WindowApp app(world.options());
        QVERIFY2(app.backend().problems().isEmpty(), qPrintable(app.backend().problems().join('\n')));
        QVERIFY(app.backend().keys().value("copy_source").toStringList().isEmpty());
    }

    void theDefaultKeysClashWithNothing() {
        World world;
        WindowApp app(world.options());
        QVERIFY2(app.backend().problems().isEmpty(), qPrintable(app.backend().problems().join('\n')));
        for (const WindowCommand &command : WindowConfig::commands())
            QCOMPARE(app.backend().keys().value(command.name).toStringList(), command.defaultKeys);
    }

    void aCatalogThatCannotBeUsedIsSaidInTheWindowAndFollowedLive() {
        World world;
        writeFile(world.home.paths.catalogsDir + "/ru.json", "{\"history\": \"журнал\"\n \"source\": \"текст\"}");
        WindowApp app(world.options());
        QCOMPARE(app.backend().problems().size(), 1);
        QVERIFY2(app.backend().problems().at(0).startsWith("i18n/ru.json is not valid JSON: "),
                 qPrintable(app.backend().problems().at(0)));
        QVERIFY(app.backend().problems().at(0).endsWith(" at line 2."));
        // Corrected in an editor, with a comment for good measure.
        writeFile(world.home.paths.catalogsDir + "/ru.json",
                  "{\n  // mine\n  \"history\": \"журнал\",\n  \"source\": \"текст\",\n}");
        QTRY_VERIFY(app.backend().problems().isEmpty());
    }

    void anActionEditedInPlaceIsCountedAgain() {
        World world;
        const QString file = world.home.paths.actionsDir + "/one.txt";
        writeFile(file, "Fix this: {text}");
        WindowApp app(world.options());
        QCOMPARE(app.backend().enabledActionCount(), 1);
        // An editor that writes into the file rather than replacing it: the
        // folder does not change, only the file does.
        QFile action(file);
        QVERIFY(action.open(QIODevice::WriteOnly | QIODevice::Truncate));
        action.write("---\nenabled: false\n---\nFix this: {text}");
        action.close();
        QTRY_COMPARE(app.backend().enabledActionCount(), 0);
        QCOMPARE(app.backend().actionCount(), 1);
        QVERIFY(action.open(QIODevice::WriteOnly | QIODevice::Truncate));
        action.write("---\noutput: sideways\n---\n{text}");
        action.close();
        QTRY_COMPARE(app.backend().actionProblemCount(), 1);
    }

    void whatIsWrongWithConfigJsonIsSaidInTheWindowAndFollowedLive() {
        World world;
        writeFile(world.home.paths.configFile, "{\"retention_day\": 0, \"colour\": 1}");
        WindowApp app(world.options());
        QCOMPARE(app.backend().problems(),
                 (QStringList{"config.json has unknown keys: colour, retention_day.",
                              "config.json: retention_day looks like retention_days misspelt. Nothing is deleted "
                              "from history until it is corrected or removed."}));
        // Corrected by an editor that writes into the file: the folder does
        // not change, only the file does.
        QFile settings(world.home.paths.configFile);
        QVERIFY(settings.open(QIODevice::WriteOnly | QIODevice::Truncate));
        settings.write("{\"retention_days\": 0}");
        settings.close();
        QTRY_VERIFY2(app.backend().problems().isEmpty(), qPrintable(app.backend().problems().join('\n')));
        // A mistake that stops every run is said here as well, with its line.
        QVERIFY(settings.open(QIODevice::WriteOnly | QIODevice::Truncate));
        settings.write("{\"retention_days\": 0\n \"paste_settle_ms\": 1}");
        settings.close();
        QTRY_COMPARE(app.backend().problems().size(), 1);
        QVERIFY2(app.backend().problems().at(0).startsWith("config.json is not valid JSON: ")
                     && app.backend().problems().at(0).endsWith(" at line 2."),
                 qPrintable(app.backend().problems().at(0)));
        // Taken away altogether, the defaults apply and nothing is wrong.
        QVERIFY(QFile::remove(world.home.paths.configFile));
        QTRY_VERIFY2(app.backend().problems().isEmpty(), qPrintable(app.backend().problems().join('\n')));
    }

    void theRealServicesCleanHistoryUpOnlyWhenTheRetentionIsBeyondDoubt() {
        TempHome home;
        FakeClock longAgo;
        longAgo.jumpDays(-400);
        const auto addOld = [&] {
            HistoryStore store(home.paths.historyDir, longAgo);
            HistoryEntry entry = store.begin();
            entry.action.file = "fix-grammar";
            entry.action.name = "Fix grammar";
            entry.action.promptTemplate = "{text}";
            entry.action.modelName = "models/gemini-3.6-flash";
            entry.sourceText = "kept on purpose";
            entry.status = EntryStatus::Succeeded;
            entry.stage = EntryStage::Delivery;
            return store.save(entry).ok();
        };
        const auto entries = [&] { return QDir(home.paths.historyDir).entryList(QDir::Files).size(); };
        SystemWindowServices services(home.paths);
        QVERIFY(addOld());
        QCOMPARE(entries(), 1);

        // The retention misspelt: the default is not what its owner meant.
        writeFile(home.paths.configFile, "{\"retention_day\": 0}");
        services.tidyHistory();
        QCOMPARE(entries(), 1);
        // A file with nothing in it says nothing.
        writeFile(home.paths.configFile, "");
        services.tidyHistory();
        QCOMPARE(entries(), 1);
        // Kept forever on purpose.
        writeFile(home.paths.configFile, "{\"retention_days\": 0}");
        services.tidyHistory();
        QCOMPARE(entries(), 1);
        // No file, in a folder that changed this very moment: it may be on
        // its way back, as when an editor saves it.
        QVERIFY(QFile::remove(home.paths.configFile));
        services.tidyHistory();
        QCOMPARE(entries(), 1);
        // No file for a while: the defaults, thirty days.
        QVERIFY(setModified(home.paths.configDir, QDateTime::currentDateTimeUtc().addSecs(-60)));
        services.tidyHistory();
        QCOMPARE(entries(), 0);

        // And a retention that is written down is followed at once.
        QVERIFY(addOld());
        writeFile(home.paths.configFile, "{\"retention_days\": 90}");
        services.tidyHistory();
        QCOMPARE(entries(), 0);
    }

    void aMistakeInWindowJsonIsShownAndTheDefaultsStay() {
        World world;
        writeFile(world.home.paths.windowConfigFile, "{\"font_size\": 18,\n \"list_width\": \"wide\"}");
        WindowApp app(world.options());
        QCOMPARE(app.backend().problems().size(), 1);
        QVERIFY(app.backend().problems().at(0).startsWith("window.json: list_width must be "));
        QCOMPARE(app.theme().fontSize(), 13);
        QCOMPARE(app.backend().keys().value("next").toStringList(), (QStringList{"J", "Down"}));

        writeFile(world.home.paths.windowConfigFile, "{\"font_size\": 18\n \"x\": 1}");
        app.backend().reload();
        QCOMPARE(app.backend().problems().size(), 1);
        QVERIFY2(app.backend().problems().at(0).contains("line 2"), qPrintable(app.backend().problems().at(0)));
    }

    void windowJsonIsFollowedLive() {
        World world;
        WindowApp app(world.options());
        QCOMPARE(app.theme().fontSize(), 13);
        QSignalSpy changed(&app.backend(), &Backend::settingsChanged);
        writeFile(world.home.paths.windowConfigFile, "{\"font_size\": 20, \"color_accent\": \"#00ff00\"}");
        QTRY_COMPARE(app.theme().fontSize(), 20);
        QCOMPARE(app.theme().accent(), QColor("#00ff00"));
        QVERIFY(changed.count() >= 1);
        // Corrected back by an editor that replaces the file.
        QVERIFY(QFile::remove(world.home.paths.windowConfigFile));
        QTRY_COMPARE(app.theme().fontSize(), 13);
        writeFile(world.home.paths.windowConfigFile, "{\"font_size\": 16}");
        QTRY_COMPARE(app.theme().fontSize(), 16);
    }

    void keysAreShownTheWayTerminalProgramsWriteThem() {
        QCOMPARE(Backend::displayKey("J"), QString("j"));
        QCOMPARE(Backend::displayKey("Shift+G"), QString("G"));
        QCOMPARE(Backend::displayKey("Ctrl+D"), QString("Ctrl+D"));
        QCOMPARE(Backend::displayKey("PgDown"), QString("PgDown"));
        QCOMPARE(Backend::displayKey("?"), QString("?"));
        QCOMPARE(Backend::displayKey("F5"), QString("F5"));
    }

    void closingTheWindowGivesUpARequestThatIsOnItsWay() {
        World world;
        {
            WindowApp app(world.options());
            QVERIFY(!world.services->stopped);
        }
        QVERIFY(world.services->stopped);
    }

    void closingGivesUpARealRequestAtOnce() {
        // A server that takes the connection and never answers, in place of Gemini.
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        qputenv("FIXER_GEMINI_BASE_URL", QString("http://127.0.0.1:%1").arg(server.serverPort()).toUtf8());
        const auto restore = qScopeGuard([] { qunsetenv("FIXER_GEMINI_BASE_URL"); });
        TempHome home;
        SystemWindowServices services(home.paths);
        std::atomic<bool> done{false};
        std::atomic<bool> failed{false};
        QThread *worker = QThread::create([&] {
            failed = !services.listModels("AIzaNotARealKey").ok();
            done = true;
        });
        worker->start();
        QTRY_VERIFY(server.hasPendingConnections());
        QVERIFY(!done);

        QElapsedTimer timer;
        timer.start();
        services.stopRequests();
        QTRY_VERIFY_WITH_TIMEOUT(done.load(), 5000);
        QVERIFY2(timer.elapsed() < 3000, qPrintable(QString::number(timer.elapsed())));
        QVERIFY(failed);
        QVERIFY(worker->wait(5000));
        delete worker;
        // And once the window is closing, nothing new sets out.
        timer.restart();
        QVERIFY(!services.listModels("AIzaNotARealKey").ok());
        QVERIFY(timer.elapsed() < 500);
    }

    void theFixerProgramOfThisWindowIsFound() {
        QTemporaryDir dir;
        const auto program = [&dir](const QString &relative) {
            const QString path = dir.filePath(relative);
            writeFile(path, "#!/bin/sh\nexit 0\n");
            QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
            return path;
        };
        QProcessEnvironment environment;
        environment.insert("PATH", dir.filePath("empty"));

        // Beside the window program: a build tree.
        const QString beside = program("build/fixer");
        QCOMPARE(findFixerProgram(dir.filePath("build"), environment), beside);
        // Where a package or cmake --install puts the two.
        bool installed = false;
        for (const char *layout : {"lib/fixer", "libexec/fixer"}) {
            QTemporaryDir prefix;
            const QString binary = prefix.filePath("bin/fixer");
            writeFile(binary, "#!/bin/sh\nexit 0\n");
            QFile::setPermissions(binary, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
            QDir().mkpath(prefix.filePath(layout));
            installed = installed || findFixerProgram(prefix.filePath(layout), environment) == binary;
        }
        QVERIFY(installed);

        // A program named in the environment, and nothing else when it is not there.
        const QString named = program("dev/my-fixer");
        environment.insert("FIXER_PROGRAM", named);
        QCOMPARE(findFixerProgram(dir.filePath("build"), environment), named);
        environment.insert("FIXER_PROGRAM", dir.filePath("dev/absent"));
        QVERIFY(findFixerProgram(dir.filePath("build"), environment).isEmpty());
        // A relative name stays this program and never becomes a bare name
        // that is looked up on PATH.
        const QString before = QDir::currentPath();
        QVERIFY(QDir::setCurrent(dir.filePath("dev")));
        environment.insert("FIXER_PROGRAM", "./my-fixer");
        const QString relative = findFixerProgram(dir.filePath("build"), environment);
        QDir::setCurrent(before);
        QVERIFY2(QDir::isAbsolutePath(relative), qPrintable(relative));
        QCOMPARE(QFileInfo(relative).canonicalFilePath(), QFileInfo(named).canonicalFilePath());
    }

    void whatDoesNotExistYetIsWatchedThroughTheFolderAboveIt() {
        QTemporaryDir dir;
        QFileSystemWatcher watcher;
        const QString folder = dir.filePath("config/fixer");
        const QString file = folder + "/window.json";
        watchPaths(watcher, {folder, file, QString()});
        // Neither exists: the nearest folder that does is watched, once.
        QCOMPARE(watcher.directories(), QStringList{dir.path()});
        QVERIFY(watcher.files().isEmpty());

        QSignalSpy changed(&watcher, &QFileSystemWatcher::directoryChanged);
        writeFile(file, "{}");
        QTRY_VERIFY(changed.count() >= 1);
        // Asked again, as every user of it does after a change, it watches the real things.
        watchPaths(watcher, {folder, file});
        QCOMPARE(watcher.directories(), QStringList{folder});
        QCOMPARE(watcher.files(), QStringList{file});

        // An editor that replaces the file drops it from the watch; asking again takes it back.
        QVERIFY(QFile::remove(file));
        writeFile(file, "{ }");
        watchPaths(watcher, {folder, file});
        QCOMPARE(watcher.files(), QStringList{file});
        watchPaths(watcher, {});
        QVERIFY(watcher.files().isEmpty() && watcher.directories().isEmpty());
    }

    void workOnAnotherThreadReportsBackAndNeverToAnObjectThatIsGone() {
        Background background(false);
        int result = 0;
        QObject owner;
        background.run<int>(&owner, [] { return 41 + 1; }, [&result](int value) { result = value; });
        QTRY_COMPARE(result, 42);

        bool reported = false;
        {
            QObject shortLived;
            background.run<int>(
                &shortLived,
                [] {
                    QThread::msleep(50);
                    return 1;
                },
                [&reported](int) { reported = true; });
        }
        background.waitForIdle();
        QTest::qWait(50);
        QVERIFY(!reported);
    }

    // ---- The real QML ----

    void theBuiltInWindowLoadsAndShowsTheSelectedOperation() {
        World world;
        world.addThree();
        WindowApp app(world.options());
        QVERIFY2(app.load(), qPrintable(app.loadErrors().join('\n')));
        QVERIFY(!app.usesOwnQml());
        QQuickWindow *window = app.window();
        QVERIFY(window);
        QCOMPARE(window->color(), QColor("#1a1b26"));
        QCOMPARE(window->title(), QString("Fixer"));
        QCOMPARE(textIn(window, "resultPane", "paneText"), QString("first result"));
        QCOMPARE(textIn(window, "sourcePane", "paneText"), QString("first source"));
        QCOMPARE(textIn(window, "resultPane", "paneInfo"), QString("pasted, 12 characters"));
        QCOMPARE(named(window, "countStatus")->property("text").toString(), QString("3 operations"));
        QVERIFY(named(window, "keyStatus")->property("text").toString().startsWith("no Gemini key"));
        QCOMPARE(named(window, "list")->property("count").toInt(), 3);
        QVERIFY(named(window, "about")->property("text").toString().startsWith("Newest"));
    }

    void whateverAnOperationHoldsIsShownAsPlainText() {
        World world;
        const QString markup = "<b>bold</b> <img src=\"http://127.0.0.1:9/pixel.png\"> <a href=\"file:///etc/passwd\">x</a>";
        world.add(1, "<i>Action</i>", EntryStatus::Failed, std::nullopt, markup, markup + " result",
                  "<img src=\"http://127.0.0.1:9/error.png\">");
        WindowApp app(world.options());
        QVERIFY(app.load());
        QQuickWindow *window = app.window();
        activate(window);

        // The markup is on screen letter for letter.
        QCOMPARE(textIn(window, "sourcePane", "paneText"), markup);
        QCOMPARE(textIn(window, "resultPane", "paneText"), markup + " result");
        QCOMPARE(textIn(window, "resultPane", "paneLead"), QString("<img src=\"http://127.0.0.1:9/error.png\">"));

        // And no text item of the window, whatever it shows, reads markup.
        int textItems = 0;
        for (QQuickItem *item : itemsOf(window->contentItem())) {
            const QVariant format = item->property("textFormat");
            if (!format.isValid())
                continue;
            ++textItems;
            QVERIFY2(format.toInt() == Qt::PlainText,
                     qPrintable(QString("%1 \"%2\" is not plain text")
                                    .arg(item->metaObject()->className(), item->property("text").toString().left(40))));
        }
        QVERIFY(textItems > 20);

        // The same holds for the keys overlay.
        QTest::keyClick(window, Qt::Key_F1);
        QCOMPARE(window->property("mode").toString(), QString("help"));
        for (QQuickItem *item : itemsOf(window->contentItem())) {
            const QVariant format = item->property("textFormat");
            if (format.isValid())
                QVERIFY(format.toInt() == Qt::PlainText);
        }
    }

    void theKeysMoveCopyAndAsk() {
        World world;
        world.addThree();
        WindowApp app(world.options());
        QVERIFY(app.load());
        QQuickWindow *window = app.window();
        activate(window);

        QTest::keyClick(window, Qt::Key_J);
        QCOMPARE(app.history().currentRow(), 1);
        QCOMPARE(textIn(window, "resultPane", "paneText"), QString("second result"));
        QTest::keyClick(window, Qt::Key_Down);
        QCOMPARE(app.history().currentRow(), 2);
        QTest::keyClick(window, Qt::Key_K);
        QCOMPARE(app.history().currentRow(), 1);
        QTest::keyClick(window, Qt::Key_G);
        QCOMPARE(app.history().currentRow(), 0);
        QTest::keyClick(window, Qt::Key_G, Qt::ShiftModifier);
        QCOMPARE(app.history().currentRow(), 2);
        QTest::keyClick(window, Qt::Key_Home);
        QCOMPARE(app.history().currentRow(), 0);

        QTest::keyClick(window, Qt::Key_C);
        QCOMPARE(world.services->copied, QList<QByteArray>{"first result"});
        QTest::keyClick(window, Qt::Key_S);
        QCOMPARE(world.services->copied.last(), QByteArray("first source"));
        QCOMPARE(named(window, "notice")->property("text").toString(), QString("Source copied"));
        QVERIFY(named(window, "notice")->isVisible());

        QTest::keyClick(window, Qt::Key_R);
        QCOMPARE(world.services->started.size(), 1);
        QTest::keyClick(window, Qt::Key_T);
        QCOMPARE(app.backend().notice(), QString("There is no key to test yet"));

        QCOMPARE(window->property("textFocus").toString(), QString("result"));
        QTest::keyClick(window, Qt::Key_Tab);
        QCOMPARE(window->property("textFocus").toString(), QString("source"));
    }

    void deletingAsksFirstAndOnlyYDeletes() {
        World world;
        world.addThree();
        WindowApp app(world.options());
        QVERIFY(app.load());
        QQuickWindow *window = app.window();
        activate(window);
        const auto mode = [window] { return window->property("mode").toString(); };

        QTest::keyClick(window, Qt::Key_D);
        QCOMPARE(mode(), QString("confirm"));
        QVERIFY(named(window, "confirm")->isVisible());
        // While the question waits no other key does anything, Enter
        // included: a slip of the hand never deletes, and nothing else
        // happens behind the question either.
        QTest::keyClick(window, Qt::Key_J);
        QTest::keyClick(window, Qt::Key_Return);
        QTest::keyClick(window, Qt::Key_Enter);
        QTest::keyClick(window, Qt::Key_Q);
        QTest::keyClick(window, Qt::Key_C);
        QCOMPARE(mode(), QString("confirm"));
        QCOMPARE(app.history().currentRow(), 0);
        QCOMPARE(app.history().count(), 3);
        QVERIFY(world.services->copied.isEmpty());
        QTest::keyClick(window, Qt::Key_N);
        QCOMPARE(mode(), QString());
        QCOMPARE(app.history().count(), 3);

        QTest::keyClick(window, Qt::Key_Delete);
        QCOMPARE(mode(), QString("confirm"));
        QTest::keyClick(window, Qt::Key_Escape);
        QCOMPARE(mode(), QString());
        QCOMPARE(app.history().count(), 3);

        // The question is about one operation. When another one is selected
        // meanwhile (a click on a row, a run that ends), the question is over
        // and y deletes nothing.
        QTest::keyClick(window, Qt::Key_D);
        app.history().setCurrentRow(1);
        QCOMPARE(mode(), QString());
        QTest::keyClick(window, Qt::Key_Y);
        QCOMPARE(app.history().count(), 3);

        QTest::keyClick(window, Qt::Key_D);
        QTest::keyClick(window, Qt::Key_Y);
        QCOMPARE(mode(), QString());
        QCOMPARE(app.history().count(), 2);
        QCOMPARE(app.history().current().value("action").toString(), QString("Oldest"));
        QCOMPARE(app.backend().notice(), QString("Deleted"));
    }

    void aSelectionInOnePaneIsTheOnlyOneAndCtrlCCopiesIt() {
        World world;
        world.addThree();
        WindowApp app(world.options());
        QVERIFY(app.load());
        QQuickWindow *window = app.window();
        activate(window);
        QQuickItem *source = named(window, "sourcePane")->findChild<QQuickItem *>("paneText");
        QQuickItem *result = named(window, "resultPane")->findChild<QQuickItem *>("paneText");
        QVERIFY(source && result);
        const auto selected = [](QQuickItem *text) { return text->property("selectedText").toString(); };

        // Nothing selected: Ctrl+C copies the result.
        QTest::keyClick(window, Qt::Key_C, Qt::ControlModifier);
        QCOMPARE(world.services->copied.last(), QByteArray("first result"));

        QVERIFY(QMetaObject::invokeMethod(result, "select", Q_ARG(int, 0), Q_ARG(int, 5)));
        QCOMPARE(selected(result), QString("first"));
        QTest::keyClick(window, Qt::Key_C, Qt::ControlModifier);
        QCOMPARE(world.services->copied.last(), QByteArray("first"));
        QCOMPARE(app.backend().notice(), QString("Selection copied"));

        // A selection in the other pane takes the first one away, so what is
        // copied is always the selection that was made last.
        QVERIFY(QMetaObject::invokeMethod(source, "select", Q_ARG(int, 6), Q_ARG(int, 12)));
        QCOMPARE(selected(source), QString("source"));
        QCOMPARE(selected(result), QString());
        QTest::keyClick(window, Qt::Key_C, Qt::ControlModifier);
        QCOMPARE(world.services->copied.last(), QByteArray("source"));
        QVERIFY(QMetaObject::invokeMethod(result, "select", Q_ARG(int, 6), Q_ARG(int, 12)));
        QCOMPARE(selected(source), QString());

        // Esc lets go of it.
        QTest::keyClick(window, Qt::Key_Escape);
        QCOMPARE(selected(result), QString());
        QTest::keyClick(window, Qt::Key_C, Qt::ControlModifier);
        QCOMPARE(world.services->copied.last(), QByteArray("first result"));
    }

    void theStatusLineSaysAWordAndTheLinesBelowTheWholeReason() {
        World world;
        const QString reason =
            "Fixer could not read the Gemini API key from the keyring: secret-tool is not installed.";
        world.services->found.error = Error{ErrorCode::Keyring, reason, {}};
        WindowApp app(world.options());
        QVERIFY(app.load());
        QQuickWindow *window = app.window();
        QCOMPARE(named(window, "keyStatus")->property("text").toString(), QString("key: cannot be read"));
        QStringList lines;
        for (QQuickItem *item : itemsOf(named(window, "problems")))
            lines << item->property("text").toString();
        QVERIFY2(lines.contains(reason), qPrintable(lines.join('|')));

        // A key that is there and fails its test.
        world.services->found = SecretLookup{SecretLookup::Source::Keyring, apiKey, std::nullopt};
        world.services->models = Error{ErrorCode::Http, "HTTP 400: API key not valid.", "400"};
        app.backend().checkKey();
        QCOMPARE(named(window, "keyStatus")->property("text").toString(), QString("key: keyring, failed its test"));
        lines.clear();
        for (QQuickItem *item : itemsOf(named(window, "problems")))
            lines << item->property("text").toString();
        QVERIFY(lines.contains("HTTP 400: API key not valid."));
    }

    void inASmallWindowTheResultKeepsItsPlace_data() {
        QTest::addColumn<QSize>("size");
        QTest::addColumn<bool>("withProblems");
        const QList<QPair<const char *, QSize>> sizes{
            {"tiny", QSize(380, 200)},         {"narrow and short", QSize(560, 300)},
            {"wide and short", QSize(1100, 260)}, {"narrow and tall", QSize(560, 900)},
            {"usual", QSize(1100, 700)},
        };
        for (const auto &size : sizes) {
            QTest::newRow(size.first) << size.second << false;
            QTest::newRow(qPrintable(QString("%1, with problems").arg(size.first))) << size.second << true;
        }
    }

    void inASmallWindowTheResultKeepsItsPlace() {
        QFETCH(QSize, size);
        QFETCH(bool, withProblems);
        World world;
        world.addThree();
        if (withProblems) {
            // Six lasting problems, most of them long enough to wrap: unknown
            // keys, colors the theme does not have, keys that clash, and a
            // keyring that cannot be read.
            writeFile(world.home.paths.windowConfigFile,
                      "{\"colour\": 1, \"color_accent\": \"no_such_color\", \"color_dim\": \"nor_this_one\", "
                      "\"key_copy_result\": [\"S\"], \"key_reload\": [\"Escape\"]}");
            world.services->found.error =
                Error{ErrorCode::Keyring,
                      "Fixer could not read the Gemini API key from the keyring: secret-tool is not installed.", {}};
        }
        WindowOptions options = world.options();
        options.size = size;
        WindowApp app(options);
        QVERIFY(app.load());
        QCOMPARE(app.backend().problems().size(), withProblems ? 6 : 0);
        QQuickWindow *window = app.window();
        // The content takes the window's size when the window is first shown.
        QVERIFY(QTest::qWaitForWindowExposed(window));
        const auto box = [](QQuickItem *item) { return item->mapRectToScene(QRectF(0, 0, item->width(), item->height())); };
        QQuickItem *source = named(window, "sourcePane");
        QQuickItem *list = named(window, "listPane");
        const int line = app.theme().lineHeight();
        const QRectF resultBox = box(named(window, "resultPane"));
        const QRectF bottomBox = box(named(window, "bottomLine"));
        const QRectF problemsBox = box(named(window, "problems"));
        const QString where = QString("result %1..%2 of window %3x%4, problems to %5, bottom line from %6")
                                  .arg(resultBox.top()).arg(resultBox.bottom()).arg(window->width())
                                  .arg(window->height()).arg(problemsBox.bottom()).arg(bottomBox.top());

        // The result is what the window is for: it has its title and three
        // lines whatever the size and whatever is wrong with the settings,
        // it is inside the window, and nothing is drawn over it.
        QVERIFY2(resultBox.height() >= line * 4, qPrintable(where));
        QVERIFY2(resultBox.top() >= problemsBox.bottom(), qPrintable(where));
        QVERIFY2(resultBox.bottom() <= bottomBox.top() + 1, qPrintable(where));
        QVERIFY2(bottomBox.bottom() <= window->height(), qPrintable(where));
        // Problems are always said, at least one line of them, and every one
        // of them is either shown or counted: "and N more" under the ones
        // shown, or "1/6" in front of the one line there is room for.
        if (withProblems) {
            QVERIFY2(problemsBox.height() >= line, qPrintable(where));
            QQuickItem *root = named(window, "root");
            const int shown = root->property("problemsShown").toInt();
            QStringList lines;
            for (QQuickItem *item : itemsOf(named(window, "problems"))) {
                if (item->isVisible() && !item->property("text").toString().isEmpty())
                    lines << item->property("text").toString();
            }
            QVERIFY2(shown >= 1 && shown <= 3, qPrintable(lines.join('|')));
            if (root->property("problemsCut").toBool()) {
                QCOMPARE(lines.size(), shown + 1);
                QCOMPARE(lines.last(), QString("and %1 more").arg(6 - shown));
            } else {
                QVERIFY(root->property("problemsCounted").toBool());
                QCOMPARE(lines.size(), shown);
                QVERIFY2(lines.first().startsWith("1/6  window.json"), qPrintable(lines.first()));
            }
        }
        // The source and the list have a pane's worth of room or are not
        // shown; neither runs into anything.
        if (source->isVisible()) {
            QVERIFY2(box(source).height() >= line * 4, qPrintable(where));
            QVERIFY2(box(source).bottom() <= resultBox.top() + 1, qPrintable(where));
        }
        if (list->isVisible()) {
            QVERIFY2(box(list).height() >= line * 3, qPrintable(where));
            QVERIFY2(box(list).top() >= problemsBox.bottom(), qPrintable(where));
            QVERIFY2(box(list).bottom() <= bottomBox.top() + 1, qPrintable(where));
            if (!window->property("wide").toBool())
                QVERIFY2(box(list).bottom() <= resultBox.top() + 1, qPrintable(where));
        }
        if (size.height() >= 700) {
            QVERIFY(source->isVisible());
            QVERIFY(list->isVisible());
        }
    }

    void aPaneThatIsHiddenHasNoSelectionToCopy() {
        World world;
        world.addThree();
        WindowApp app(world.options());
        QVERIFY(app.load());
        QQuickWindow *window = app.window();
        activate(window);
        QQuickItem *sourcePane = named(window, "sourcePane");
        QQuickItem *source = sourcePane->findChild<QQuickItem *>("paneText");
        QVERIFY(sourcePane->isVisible());
        QVERIFY(QMetaObject::invokeMethod(source, "select", Q_ARG(int, 0), Q_ARG(int, 5)));
        QCOMPARE(source->property("selectedText").toString(), QString("first"));

        // The window is made small (Hyprland retiles when another window
        // opens): the panes stack, the source pane goes, and its selection
        // goes with it.
        window->resize(560, app.theme().lineHeight() * 14);
        QTRY_VERIFY(!sourcePane->isVisible());
        QCOMPARE(source->property("selectedText").toString(), QString());
        QTest::keyClick(window, Qt::Key_C, Qt::ControlModifier);
        QCOMPARE(world.services->copied.last(), QByteArray("first result"));
    }

    void whileTheKeyIsTypedLettersAreLetters() {
        World world;
        world.addThree();
        WindowApp app(world.options());
        QVERIFY(app.load());
        QQuickWindow *window = app.window();
        activate(window);

        QTest::keyClick(window, Qt::Key_A);
        QCOMPARE(window->property("mode").toString(), QString("key"));
        QQuickItem *input = named(window, "keyInput");
        QVERIFY(input->hasActiveFocus());
        // Every one of these is a command outside the prompt.
        type(window, "qjdcx");
        QCOMPARE(input->property("text").toString(), QString("qjdcx"));
        QCOMPARE(input->property("displayText").toString(), QString("*****"));
        QCOMPARE(app.history().currentRow(), 0);
        QVERIFY(window->isVisible());
        QVERIFY(world.services->copied.isEmpty());

        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(window->property("mode").toString(), QString());
        QCOMPARE(world.services->storedKeys, QStringList{"qjdcx"});
        QCOMPARE(input->property("text").toString(), QString());
        QVERIFY(named(window, "keyStatus")->property("text").toString().contains("3 models"));

        // Esc leaves the prompt and forgets what was typed.
        QTest::keyClick(window, Qt::Key_A);
        type(window, "secret");
        QTest::keyClick(window, Qt::Key_Escape);
        QCOMPARE(window->property("mode").toString(), QString());
        QCOMPARE(input->property("text").toString(), QString());
        QCOMPARE(world.services->storedKeys.size(), 1);
        // And the keys are commands again.
        QTest::keyClick(window, Qt::Key_J);
        QCOMPARE(app.history().currentRow(), 1);
    }

    void theKeysOverlayListsEveryCommand() {
        World world;
        WindowApp app(world.options());
        QVERIFY(app.load());
        QQuickWindow *window = app.window();
        activate(window);
        QQuickItem *help = named(window, "help");
        QVERIFY(!help->isVisible());
        // On a desktop the keyboard layout turns Shift+/ into this key; a
        // test has no layout, so it sends the key itself.
        QTest::keyClick(window, Qt::Key_Question);
        QVERIFY(help->isVisible());
        QStringList shown;
        for (QQuickItem *item : itemsOf(help))
            shown << item->property("text").toString();
        for (const WindowCommand &command : WindowConfig::commands())
            QVERIFY2(shown.contains(command.description), qPrintable(command.name));
        // And the keys that are not settings, so nobody looks for them in window.json.
        for (const char *fixed : {"Ctrl+C", "Esc", "y, n"})
            QVERIFY2(shown.contains(fixed), fixed);
        QVERIFY(shown.contains("fixer 9.9.9"));
        QTest::keyClick(window, Qt::Key_Escape);
        QVERIFY(!help->isVisible());
    }

    void keysSetInWindowJsonDriveTheWindow() {
        World world;
        world.addThree();
        writeFile(world.home.paths.windowConfigFile, "{\"key_next\": [\"N\"], \"key_copy_result\": [\"Y\"]}");
        WindowApp app(world.options());
        QVERIFY(app.load());
        QQuickWindow *window = app.window();
        activate(window);
        QTest::keyClick(window, Qt::Key_J);
        QCOMPARE(app.history().currentRow(), 0);
        QTest::keyClick(window, Qt::Key_N);
        QCOMPARE(app.history().currentRow(), 1);
        QTest::keyClick(window, Qt::Key_C);
        QVERIFY(world.services->copied.isEmpty());
        QTest::keyClick(window, Qt::Key_Y);
        QCOMPARE(world.services->copied, QList<QByteArray>{"second result"});
        const QStringList hints = [&] {
            QStringList texts;
            for (QQuickItem *item : itemsOf(named(window, "hints")))
                texts << item->property("text").toString();
            return texts;
        }();
        QVERIFY(hints.contains("y"));
        QVERIFY(!hints.contains("c"));
    }

    void anEmptyHistorySaysWhatToDoFirst() {
        World world;
        WindowApp app(world.options());
        QVERIFY(app.load());
        QQuickWindow *window = app.window();
        QVERIFY(named(window, "emptyList")->isVisible());
        QCOMPARE(named(window, "countStatus")->property("text").toString(), QString("0 operations"));
        QCOMPARE(textIn(window, "resultPane", "panePlaceholder"), QString());
    }

    void theWindowFollowsThemeAndLanguageWithoutARestart() {
        World world;
        world.addThree();
        WindowApp app(world.options());
        QVERIFY(app.load());
        QQuickWindow *window = app.window();
        QCOMPARE(textIn(window, "sourcePane", "paneTitle"), QString("source"));
        writeFile(world.omarchy.filePath("theme/colors.toml"), latte);
        QTRY_COMPARE(window->color(), QColor("#eff1f5"));
        writeFile(world.languageFile(), "ru\n");
        QTRY_COMPARE(textIn(window, "sourcePane", "paneTitle"), QString("исходник"));
        QCOMPARE(named(window, "countStatus")->property("text").toString(), QString("3 операции"));
    }

    void aNarrowWindowStacksThePanes() {
        World world;
        world.addThree();
        WindowOptions options = world.options();
        options.size = QSize(560, 700);
        WindowApp app(options);
        QVERIFY(app.load());
        QQuickWindow *window = app.window();
        QCOMPARE(window->width(), 560);
        QVERIFY(!window->property("wide").toBool());
        QQuickItem *list = named(window, "list");
        QQuickItem *source = named(window, "sourcePane");
        QVERIFY(source->mapToScene(QPointF(0, 0)).y() > list->mapToScene(QPointF(0, 0)).y() + list->height() - 1);
    }

    void aPictureOfTheWindowCanBeTaken() {
        World world;
        world.addThree();
        WindowApp app(world.options());
        QVERIFY(app.load());
        QTemporaryDir dir;
        const QString file = dir.filePath("window.png");
        QVERIFY(app.grabTo(file));
        const QImage image(file);
        QVERIFY(!image.isNull());
        QVERIFY(image.width() >= 1100);
        // Something was drawn: the picture is not one flat color.
        QSet<QRgb> colors;
        for (int x = 0; x < image.width(); x += 7)
            for (int y = 0; y < image.height(); y += 7)
                colors.insert(image.pixel(x, y));
        QVERIFY(colors.size() > 3);
    }

    void everyWordOfTheWindowIsInBothCatalogs() {
        QSet<QString> texts;
        // What the QML says, what the program says in the bottom line, and
        // what the keys overlay lists.
        static const QRegularExpression inQml("qsTr\\(\"((?:[^\"\\\\]|\\\\.)*)\"");
        for (const QString &name : WindowApp::builtInFiles()) {
            QFile file(":/window/" + name);
            QVERIFY(file.open(QIODevice::ReadOnly));
            for (auto match = inQml.globalMatch(QString::fromUtf8(file.readAll())); match.hasNext();)
                texts.insert(match.next().captured(1));
        }
        QVERIFY(texts.size() > 40);
        static const QRegularExpression inCpp("QT_TR_NOOP\\(\"((?:[^\"\\\\]|\\\\.)*)\"\\)");
        QFile source(QString(FIXER_SOURCE_DIR) + "/src/window/backend.cpp");
        QVERIFY(source.open(QIODevice::ReadOnly));
        int said = 0;
        for (auto match = inCpp.globalMatch(QString::fromUtf8(source.readAll())); match.hasNext();) {
            texts.insert(match.next().captured(1));
            ++said;
        }
        QVERIFY2(said >= 22, qPrintable(QString::number(said)));
        for (const WindowCommand &command : WindowConfig::commands())
            texts.insert(command.description);
        for (const char *label : {"settings", "window", "actions", "texts", "window files", "history"})
            texts.insert(label);

        const auto catalog = [](const QString &path) {
            QFile file(path);
            return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
        };
        const QJsonObject english = catalog(":/i18n/en.json");
        const QJsonObject russian = catalog(":/i18n/ru.json");
        QVERIFY(!english.isEmpty() && !russian.isEmpty());
        for (const QString &text : std::as_const(texts)) {
            QVERIFY2(english.contains(text), qPrintable("not in en.json: " + text));
            QVERIFY2(russian.contains(text), qPrintable("not in ru.json: " + text));
        }
    }

    // ---- The user's own window ----

    void ejectWritesTheWindowsFilesOnceAndTheCopyIsUsed() {
        World world;
        world.addThree();
        const QString folder = world.home.paths.windowDir;
        const Result<QStringList> written = WindowApp::eject(folder, false);
        QVERIFY(written.ok());
        QVERIFY(written.value().size() >= 7);
        QCOMPARE(written.value().size(), WindowApp::builtInFiles().size());
        QVERIFY(QFileInfo::exists(folder + "/Main.qml"));
        QVERIFY(QFileInfo::exists(folder + "/TextPane.qml"));

        // A file that is there is the user's: it is left alone.
        writeFile(folder + "/Hint.qml", "import QtQuick\nItem { property string key; property string label; property bool available; signal clicked() }\n");
        const Result<QStringList> again = WindowApp::eject(folder, false);
        QVERIFY(again.ok());
        QVERIFY(again.value().isEmpty());
        QVERIFY(QFile(folder + "/Hint.qml").size() < 200);

        WindowApp app(world.options());
        QVERIFY2(app.load(), qPrintable(app.loadErrors().join('\n')));
        QVERIFY(app.usesOwnQml());
        QCOMPARE(textIn(app.window(), "resultPane", "paneText"), QString("first result"));

        const Result<QStringList> forced = WindowApp::eject(folder, true);
        QVERIFY(forced.ok());
        QCOMPARE(forced.value().size(), WindowApp::builtInFiles().size());
        QVERIFY(QFile(folder + "/Hint.qml").size() > 200);
    }

    void aBrokenWindowOfTheUsersFallsBackToTheBuiltInOneAndSaysSo() {
        World world;
        world.addThree();
        writeFile(world.home.paths.windowDir + "/Main.qml", "import QtQuick\nWindow { this is not QML }\n");
        WindowApp app(world.options());
        QVERIFY(app.load());
        QVERIFY(!app.usesOwnQml());
        QVERIFY(!app.loadErrors().isEmpty());
        QCOMPARE(app.backend().problems().size(), 1);
        QVERIFY(app.backend().problems().at(0).contains("did not load"));
        QCOMPARE(textIn(app.window(), "resultPane", "paneText"), QString("first result"));
        qmlWarnings.clear();   // the broken file's own complaint is the point of this test
    }

    void builtInIgnoresTheUsersWindow() {
        World world;
        writeFile(world.home.paths.windowDir + "/Main.qml",
                  "import QtQuick\nWindow { objectName: \"mine\"; visible: true; width: 300; height: 200 }\n");
        {
            WindowApp app(world.options());
            QVERIFY(app.load());
            QVERIFY(app.usesOwnQml());
            QCOMPARE(app.window()->objectName(), QString("mine"));
        }
        WindowOptions options = world.options();
        options.builtInOnly = true;
        WindowApp app(options);
        QVERIFY(app.load());
        QVERIFY(!app.usesOwnQml());
        QVERIFY(app.window()->objectName() != "mine");
    }

    void theWindowStartsWhereItIsToldTo() {
        World world;
        world.addThree();
        WindowOptions options = world.options();
        options.startRow = 3;
        options.startMode = "help";
        WindowApp app(options);
        QVERIFY(app.load());
        QCOMPARE(app.history().currentRow(), 2);
        QCOMPARE(app.window()->property("mode").toString(), QString("help"));
    }
};

QTEST_MAIN(WindowTests)
#include "window_tests.moc"
