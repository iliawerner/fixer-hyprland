#include "backend.h"

#include <QClipboard>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHash>
#include <QKeySequence>
#include <QRegularExpression>

#include <algorithm>

#include "actions.h"
#include "clock.h"
#include "config.h"
#include "history.h"
#include "localizer.h"
#include "messages.h"
#include "textutil.h"
#include "watch.h"

namespace fixer {

namespace {

constexpr int runningPollMs = 5000;
constexpr int followRetryMs = 15000;
constexpr int maxKeyChars = 4096;

// An entry's id as Fixer writes it. Anything else never becomes an argument
// of another program.
bool isEntryId(const QString &id) {
    static const QRegularExpression uuid("^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$");
    return uuid.match(id).hasMatch() && !id.endsWith('\n');
}

// A key sequence as Qt understands it, which is the same for two spellings
// of one key ("Delete" and "Del"). Empty when Qt does not know a key in it.
QKeySequence parsedKey(const QString &text) {
    const QKeySequence sequence = QKeySequence::fromString(text, QKeySequence::PortableText);
    for (int index = 0; index < sequence.count(); ++index) {
        if (sequence[index].key() == Qt::Key_unknown)
            return {};
    }
    return sequence;
}

// Whether two key sequences get in each other's way: they are the same, or
// one begins with the other. Qt acts on "G" the moment it is pressed, so a
// command on "G, C" would never be reached while another has "G".
bool clash(const QKeySequence &first, const QKeySequence &second) {
    const int shared = qMin(first.count(), second.count());
    for (int index = 0; index < shared; ++index) {
        if (first[index] != second[index])
            return false;
    }
    return shared > 0;
}

// A key that somebody has: a command, or the window itself.
struct KeyOwner {
    QKeySequence key;
    QString command;   // empty for a key that is not a setting
    QString written;   // as its setting spells it, or what the fixed key always does
};

// The keys that are not settings, each with what it always does. No command
// may have one of them: two shortcuts with one key cancel each other out in
// Qt, and then neither would work.
QList<KeyOwner> fixedKeys() {
    QList<KeyOwner> keys{
        {parsedKey("Escape"), {}, "Esc always leaves a question, the key prompt and the keys"}};
    const QList<QKeySequence> copies = QKeySequence::keyBindings(QKeySequence::Copy);
    for (const QKeySequence &copy : copies)
        keys << KeyOwner{copy, {}, "it always copies the text selected with the mouse"};
    return keys;
}

// A fingerprint of a key, to tell whether a key that is looked up is the one
// that was tested. The key itself is not kept.
QByteArray printOf(const QString &key) {
    return QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Sha256);
}

// "~/.config/fixer/config.json" for a path inside the home folder.
QString shortPath(const QString &path) {
    const QString home = QDir::homePath();
    return path.startsWith(home + '/') ? '~' + path.mid(home.size()) : path;
}

} // namespace

Backend::Backend(Deps deps, QObject *parent) : QObject(parent), m_deps(std::move(deps)) {
    m_debounce.setSingleShot(true);
    m_debounce.setInterval(120);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, [this] { m_debounce.start(); });
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, [this] { m_debounce.start(); });
    connect(&m_debounce, &QTimer::timeout, this, [this] {
        loadSettings();
        refreshActions();
    });

    // A run that dies leaves its entry marked running, and nothing changes in
    // the folder to say so. While one is listed, the list is put right every
    // few seconds, the way every fixer command does when it starts.
    m_runningPoll.setInterval(runningPollMs);
    connect(&m_runningPoll, &QTimer::timeout, this, &Backend::tidy);
    m_followTimeout.setSingleShot(true);
    m_followTimeout.setInterval(followRetryMs);
    connect(&m_followTimeout, &QTimer::timeout, this, [this] { m_followRetryOf.clear(); });
    connect(m_deps.history, &HistoryModel::countChanged, this, [this] {
        if (m_deps.history->anyRunning() != m_runningPoll.isActive()) {
            if (m_deps.history->anyRunning())
                m_runningPoll.start();
            else
                m_runningPoll.stop();
        }
        followRetry();
    });
    // The theme's own findings (a color the theme does not have) are shown
    // with the rest.
    connect(m_deps.theme, &Theme::changed, this, &Backend::problemsChanged);

    loadSettings();
    refreshActions();
    lookUpKey();
    // The list is read at once, and once more when history has been put
    // right; the second look costs nothing when nothing changed.
    m_deps.history->reload();
    tidy();
}

QStringList Backend::problems() const {
    QStringList all = m_settingsProblems + m_deps.theme->problems() + m_catalogProblems + m_otherProblems;
    // Why the key cannot be read or failed its test is a whole sentence; the
    // status line only has room for a word about it.
    if (!m_keyError.isEmpty())
        all << m_keyError;
    return all;
}

QVariantList Backend::files() const {
    const Paths &paths = m_deps.paths;
    const auto row = [](const QString &label, const QString &path) {
        return QVariantMap{{"label", label}, {"path", shortPath(path)}};
    };
    return {
        row("settings", paths.configFile),      row("window", paths.windowConfigFile),
        row("actions", paths.actionsDir + '/'), row("texts", paths.catalogsDir + '/'),
        row("window files", paths.windowDir + '/'), row("history", paths.historyDir + '/'),
    };
}

void Backend::addProblem(const QString &sentence) {
    m_otherProblems << sentence;
    emit problemsChanged();
}

// ---- Saying what happened ----------------------------------------------------
//
// Every text that can appear on the bottom line is wrapped in QT_TR_NOOP
// where it is said. The macro changes nothing; it marks the text, so that a
// test can find them all and check that the catalogs know each one.

void Backend::say(const QString &english, bool isError) {
    m_notice = m_deps.translator->text(english);
    m_noticeIsError = isError;
    ++m_noticeSerial;
    emit noticeChanged();
}

void Backend::sayError(const Error &error) {
    m_notice = describe(error);
    m_noticeIsError = true;
    ++m_noticeSerial;
    emit noticeChanged();
}

QString Backend::describe(const Error &error) const {
    // The same wording, patterns and catalogs as the notifications.
    const Localizer localizer(m_deps.translator->language(), ":/i18n", m_deps.paths.catalogsDir);
    return Messages(localizer).describe(error);
}

// ---- Copying -------------------------------------------------------------------

void Backend::copy(const QString &text, const QString &done) {
    WindowServices *services = m_deps.services;
    const QByteArray utf8 = text.toUtf8();
    m_deps.background->run<VoidResult>(
        this, [services, utf8] { return services->copyText(utf8); },
        [this, text, done](VoidResult copied) {
            if (!copied.ok()) {
                // Without wl-copy the window's own clipboard still works; the
                // text then lasts as long as the window, or as a clipboard
                // manager keeps it.
                QClipboard *clipboard = QGuiApplication::clipboard();
                if (!clipboard)
                    return sayError(copied.error());
                clipboard->setText(text);
            }
            say(done);
        });
}

void Backend::copyResult() {
    const std::optional<HistoryEntry> entry = m_deps.history->entry(m_deps.history->currentId());
    if (!entry)
        return;
    if (entry->result.isEmpty())
        return say(QT_TR_NOOP("This operation has no result"));
    copy(entry->result, QT_TR_NOOP("Result copied"));
}

void Backend::copySource() {
    const std::optional<HistoryEntry> entry = m_deps.history->entry(m_deps.history->currentId());
    if (!entry)
        return;
    if (entry->sourceText.isEmpty())
        return say(QT_TR_NOOP("This operation has no source text"));
    copy(entry->sourceText, QT_TR_NOOP("Source copied"));
}

void Backend::copyText(const QString &text) {
    if (!text.isEmpty())
        copy(text, QT_TR_NOOP("Selection copied"));
}

// ---- Operations ----------------------------------------------------------------

void Backend::retry() {
    const QString id = m_deps.history->currentId();
    if (id.isEmpty())
        return;
    if (!isEntryId(id))
        return say(QT_TR_NOOP("This operation cannot be run again"), true);
    if (m_deps.fixerProgram.isEmpty())
        return say(QT_TR_NOOP("The fixer program was not found"), true);
    WindowServices *services = m_deps.services;
    const QString program = m_deps.fixerProgram;
    m_deps.background->run<bool>(
        this, [services, program, id] { return services->start(program, {"retry", id}); },
        [this, id](bool started) {
            if (!started)
                return say(QT_TR_NOOP("The fixer program could not be started"), true);
            // The repetition writes an entry of its own that names this one.
            // That entry is the one to look at; it is waited for a while and
            // no longer, because a retry that finds a run in progress writes
            // none.
            m_followRetryOf = id;
            m_followTimeout.start();
            say(QT_TR_NOOP("Running it again — the result will be on the clipboard"));
            followRetry();
        });
}

void Backend::followRetry() {
    if (m_followRetryOf.isEmpty())
        return;
    const int row = m_deps.history->rowOfRetry(m_followRetryOf);
    if (row < 0)
        return;
    // An earlier repetition of the same operation is not the one asked for now.
    const QDateTime created = m_deps.history->data(m_deps.history->index(row), HistoryModel::CreatedRole).toDateTime();
    const qint64 sinceAsked = followRetryMs - m_followTimeout.remainingTime();
    if (created.msecsTo(QDateTime::currentDateTime()) > sinceAsked + 2000)
        return;
    m_followRetryOf.clear();
    m_followTimeout.stop();
    m_deps.history->setCurrentRow(row);
}

bool Backend::canRemove() {
    const std::optional<HistoryEntry> entry = m_deps.history->entry(m_deps.history->currentId());
    if (!entry)
        return false;
    if (entry->status == EntryStatus::Running) {
        say(QT_TR_NOOP("A running operation cannot be deleted — stop it first"));
        return false;
    }
    return true;
}

void Backend::remove(const QString &id) {
    const std::optional<HistoryEntry> entry = m_deps.history->entry(id);
    if (!entry)
        return say(QT_TR_NOOP("That operation is no longer in the list"));
    if (entry->status == EntryStatus::Running)
        return say(QT_TR_NOOP("A running operation cannot be deleted — stop it first"));
    SystemClock clock;
    const VoidResult removed = HistoryStore(m_deps.paths.historyDir, clock).remove(id);
    if (!removed.ok())
        return sayError(removed.error());
    say(QT_TR_NOOP("Deleted"));
    m_deps.history->reload();
}

void Backend::cancelRun() {
    WindowServices *services = m_deps.services;
    m_deps.background->run<Result<bool>>(
        this, [services] { return services->cancelRun(); },
        [this](Result<bool> cancelled) {
            if (!cancelled.ok())
                return sayError(cancelled.error());
            say(cancelled.value() ? QT_TR_NOOP("Stopping the run") : QT_TR_NOOP("Nothing is running"));
        });
}

void Backend::tidy() {
    WindowServices *services = m_deps.services;
    m_deps.background->run<bool>(
        this,
        [services] {
            services->tidyHistory();
            return true;
        },
        [this](bool) { m_deps.history->reload(); });
}

// ---- The key ---------------------------------------------------------------------

void Backend::setKey(const QString &state, const QString &error, int models, bool busy) {
    const bool errorChanged = error != m_keyError;
    m_keyState = state;
    m_keyError = error;
    m_keyModels = models;
    m_keyBusy = busy;
    emit keyChanged();
    if (errorChanged)
        emit problemsChanged();
}

void Backend::lookUpKey() {
    ++m_keySerial;
    setKey("checking", {}, -1, false);
    if (m_lookupInFlight) {
        m_lookupAgain = true;
        return;
    }
    startLookup();
}

void Backend::startLookup() {
    m_lookupInFlight = true;
    m_lookupAgain = false;
    const int serial = m_keySerial;
    WindowServices *services = m_deps.services;
    m_deps.background->runSlow<SecretLookup>(
        this, [services] { return services->lookupKey(); },
        [this, serial](SecretLookup found) {
            m_lookupInFlight = false;
            if (m_lookupAgain) {
                // Asked again while this one waited: its answer may be older
                // than what was asked about. A save or a test that is busy
                // now will say what it finds; otherwise look afresh.
                m_lookupAgain = false;
                if (!m_keyBusy)
                    startLookup();
                return;
            }
            // A save or a test that started since knows more than this does.
            if (serial != m_keySerial)
                return;
            showFound(found);
        });
}

// Shows where the key comes from, with what its last test found when it is
// still the key that was tested. The key itself is looked at and dropped.
void Backend::showFound(const SecretLookup &found) {
    if (found.error)
        return setKey("unavailable", describe(*found.error), -1, false);
    if (found.source == SecretLookup::Source::None) {
        m_testedSource.clear();
        m_testedKeyPrint.clear();
        return setKey("missing", {}, -1, false);
    }
    const QString source = found.source == SecretLookup::Source::Environment ? "environment" : "keyring";
    if (source == m_testedSource && printOf(found.key) == m_testedKeyPrint)
        return setKey(source, m_testedError, m_testedModels, false);
    setKey(source, {}, -1, false);
}

void Backend::testKey(const QString &key, const QString &source, int serial) {
    setKey(source, {}, -1, true);
    WindowServices *services = m_deps.services;
    m_deps.background->runSlow<Result<QStringList>>(
        this, [services, key] { return services->listModels(key); },
        [this, key, source, serial](Result<QStringList> models) {
            if (serial != m_keySerial)
                return;
            // Remembered with the key's fingerprint, so that looking the key
            // up again shows this result for as long as the key is the same.
            m_testedSource = source;
            m_testedKeyPrint = printOf(key);
            m_testedError = models.ok() ? QString() : describe(models.error());
            m_testedModels = models.ok() ? int(models.value().size()) : -1;
            setKey(source, m_testedError, m_testedModels, false);
            if (models.ok())
                say(QT_TR_NOOP("The key works"));
            else
                say(QT_TR_NOOP("The key did not pass the test"), true);
        });
}

void Backend::saveKey(const QString &typed) {
    const QString key = typed.trimmed();
    if (key.isEmpty())
        return say(QT_TR_NOOP("No key was entered"));
    if (key.size() > maxKeyChars)
        return say(QT_TR_NOOP("That is too long to be a key"), true);
    if (m_keyBusy)
        return;
    const int serial = ++m_keySerial;
    setKey("checking", {}, -1, true);
    WindowServices *services = m_deps.services;
    struct Stored {
        VoidResult result = success();
        SecretLookup found;
    };
    m_deps.background->runSlow<Stored>(
        this,
        [services, key] {
            Stored stored;
            stored.result = services->storeKey(key);
            // Looked up again rather than assumed: GEMINI_API_KEY wins over
            // the keyring, and then that is the key that will be used.
            if (stored.result.ok())
                stored.found = services->lookupKey();
            return stored;
        },
        [this, serial](Stored stored) {
            if (serial != m_keySerial)
                return;
            m_keyBusy = false;
            if (!stored.result.ok()) {
                sayError(stored.result.error());
                return lookUpKey();
            }
            if (stored.found.error || stored.found.source == SecretLookup::Source::None)
                return lookUpKey();
            if (stored.found.source == SecretLookup::Source::Environment) {
                // The key that was typed is in the keyring and is not the one
                // in use. Testing the other one now would end in "The key
                // works" about a key the user did not type.
                showFound(stored.found);
                return say(QT_TR_NOOP("Saved — but GEMINI_API_KEY is set and is used instead"));
            }
            testKey(stored.found.key, "keyring", serial);
        });
}

void Backend::checkKey() {
    if (m_keyBusy)
        return;
    const int serial = ++m_keySerial;
    setKey("checking", {}, -1, true);
    WindowServices *services = m_deps.services;
    m_deps.background->runSlow<SecretLookup>(
        this, [services] { return services->lookupKey(); },
        [this, serial](SecretLookup found) {
            if (serial != m_keySerial)
                return;
            if (found.error || found.source == SecretLookup::Source::None) {
                showFound(found);
                if (!found.error)
                    say(QT_TR_NOOP("There is no key to test yet"));
                return;
            }
            testKey(found.key, found.source == SecretLookup::Source::Environment ? "environment" : "keyring", serial);
        });
}

// ---- Folders -------------------------------------------------------------------

void Backend::openFolder(const QString &path) {
    WindowServices *services = m_deps.services;
    m_deps.background->run<bool>(
        this, [services, path] { return services->start("xdg-open", {path}); },
        [this](bool started) {
            if (!started)
                say(QT_TR_NOOP("The folder could not be opened: xdg-open did not start"), true);
        });
}

void Backend::openActionsFolder() {
    // A fresh install has no actions folder yet. Opening it is a reason to
    // make it, with the first action in it, like `fixer actions` does.
    const Result<bool> created = ActionStore(m_deps.paths.actionsDir).ensureFirstRun();
    if (!created.ok())
        return sayError(created.error());
    if (created.value()) {
        refreshActions();
        rearm();
    }
    openFolder(m_deps.paths.actionsDir);
}

void Backend::openConfigFolder() {
    if (!QDir().mkpath(m_deps.paths.configDir))
        return say(QT_TR_NOOP("The settings folder could not be created"), true);
    rearm();
    openFolder(m_deps.paths.configDir);
}

// ---- Settings and actions --------------------------------------------------------

QString Backend::displayKey(const QString &sequence) {
    if (sequence.size() == 1 && sequence.at(0).isLetter())
        return sequence.toLower();
    const QString shift = "Shift+";
    if (sequence.startsWith(shift) && sequence.size() == shift.size() + 1 && sequence.at(shift.size()).isLetter())
        return sequence.mid(shift.size()).toUpper();
    return sequence;
}

QString Backend::keyLabel(const QString &command) const {
    const QStringList sequences = m_keys.value(command).toStringList();
    return sequences.isEmpty() ? QString() : displayKey(sequences.first());
}

// Gives every command its keys so that no two keys get in each other's way:
// none belongs to two commands, none begins with another's (Qt acts on "G"
// at once, so "G, C" would never be reached), and none of the fixed keys
// belongs to any. In Qt two shortcuts with one key cancel each other out,
// and the key then does nothing at all. What the user set in window.json
// comes first; a key they gave to one command is that command's, whichever
// command had it by default. Everything that was not given is said in a
// problem line.
void Backend::assignKeys(const WindowConfig &config) {
    const QList<KeyOwner> fixed = fixedKeys();
    QList<KeyOwner> owners;                    // the keys given so far
    QHash<QString, QStringList> usable;        // command → its sequences as written
    const QList<WindowCommand> &all = WindowConfig::commands();

    const auto claim = [&](const WindowCommand &command, bool setByUser) {
        if (config.keys.contains(command.name) != setByUser)
            return;
        for (const QString &sequence : config.keysFor(command.name)) {
            const QString shown = singleLine(sequence, 40);
            const QKeySequence key = parsedKey(sequence);
            if (key.isEmpty()) {
                m_settingsProblems << QString("window.json: key_%1 has a key Qt does not know: %2.").arg(command.name, shown);
                continue;
            }
            const auto inTheWay = [&key](const KeyOwner &owner) { return clash(owner.key, key); };
            const auto reserved = std::find_if(fixed.constBegin(), fixed.constEnd(), inTheWay);
            if (reserved != fixed.constEnd()) {
                m_settingsProblems << QString("window.json: key_%1 cannot use %2: %3.").arg(command.name, shown, reserved->written);
                continue;
            }
            const auto taken = std::find_if(owners.constBegin(), owners.constEnd(), inTheWay);
            if (taken == owners.constEnd()) {
                owners << KeyOwner{key, command.name, shown};
                usable[command.name] << sequence;
            } else if (taken->command == command.name && taken->key == key) {
                continue;   // written twice for the same command
            } else if (taken->command == command.name) {
                m_settingsProblems << QString("window.json: key_%1 cannot use %2: it gets in the way of %3, another key "
                                              "of key_%1.")
                                          .arg(command.name, shown, taken->written);
            } else if (taken->key != key) {
                // One begins with the other: only the shorter one would ever act.
                m_settingsProblems << (setByUser
                    ? QString("window.json: key_%1 cannot use %2: it gets in the way of %3, the key of key_%4.")
                          .arg(command.name, shown, taken->written, taken->command)
                    : QString("window.json: key_%1 takes %2, which gets in the way of %3; give key_%4 another key, "
                              "or [] to say it needs none.")
                          .arg(taken->command, taken->written, shown, command.name));
            } else if (setByUser) {
                m_settingsProblems << QString("window.json: key_%1 cannot use %2: key_%3 already has it.")
                                          .arg(command.name, shown, taken->command);
            } else {
                // Spelt the way the user wrote it: "Del" is what they will look for.
                m_settingsProblems << QString("window.json: key_%1 takes %2, which key_%3 had; give key_%3 another "
                                              "key, or [] to say it needs none.")
                                          .arg(taken->command, taken->written, command.name);
            }
        }
    };
    for (const WindowCommand &command : all)
        claim(command, true);
    for (const WindowCommand &command : all)
        claim(command, false);

    QVariantMap keys;
    QVariantList commands;
    for (const WindowCommand &command : all) {
        const QStringList sequences = usable.value(command.name);
        QStringList shown;
        for (const QString &sequence : sequences)
            shown << displayKey(sequence);
        keys.insert(command.name, sequences);
        commands << QVariantMap{
            {"name", command.name}, {"keys", shown.join(", ")}, {"description", command.description}};
    }
    m_keys = keys;
    m_commands = commands;
}

void Backend::loadSettings() {
    m_settingsProblems.clear();
    QStringList unknown;
    const Result<WindowConfig> loaded = WindowConfig::load(m_deps.paths.windowConfigFile, &unknown);
    WindowConfig config;
    if (loaded.ok()) {
        config = loaded.value();
    } else {
        // Until the mistake is corrected the window looks the way it does
        // without the file, and says what is wrong.
        m_settingsProblems << loaded.error().message;
    }
    if (!unknown.isEmpty()) {
        QStringList names;
        for (const QString &key : std::as_const(unknown))
            names << singleLine(key, 60);
        m_settingsProblems << QString("window.json has unknown keys: %1.").arg(names.join(", "));
    }
    // config.json belongs to the runs, not to the window, but this is where
    // its owner looks: a mistake in it stops every run, and a key Fixer does
    // not know is a setting that is not in effect.
    QStringList unknownSettings;
    const Result<Config> settings = Config::load(m_deps.paths.configFile, &unknownSettings);
    if (!settings.ok())
        m_settingsProblems << settings.error().message;
    if (!unknownSettings.isEmpty()) {
        QStringList names;
        for (const QString &key : std::as_const(unknownSettings))
            names << singleLine(key, 60);
        m_settingsProblems << QString("config.json has unknown keys: %1.").arg(names.join(", "));
    }
    if (settings.ok() && !settings.value().retentionWarning().isEmpty())
        m_settingsProblems << settings.value().retentionWarning();
    assignKeys(config);
    // A catalog of the user's own that cannot be read is ignored everywhere;
    // here is where they are told.
    m_catalogProblems = userCatalogProblems(m_deps.paths.catalogsDir);

    m_deps.history->setLimit(config.historyLimit);
    m_deps.history->setFormats(config.timeFormat, config.dateFormat, config.detailFormat);
    m_deps.theme->setConfig(config);   // emits Theme::changed, which re-reads problems()
    rearm();
    emit settingsChanged();
    emit problemsChanged();
}

void Backend::refreshActions() {
    const ActionStore::Listing listing = ActionStore(m_deps.paths.actionsDir).list();
    int enabled = 0;
    for (const Action &action : listing.actions)
        enabled += action.enabled ? 1 : 0;
    m_actionCount = int(listing.actions.size());
    m_enabledActionCount = enabled;
    m_actionProblemCount = int(listing.problems.size());
    emit actionsChanged();
}

void Backend::rearm() {
    // The settings file, the actions and the catalogs, whether they exist
    // yet or not. A folder tells when a file comes, goes or is replaced; only
    // the file itself tells when an editor writes into it, so each one is
    // watched as well.
    const Paths &paths = m_deps.paths;
    QStringList watched{paths.configDir, paths.configFile, paths.windowConfigFile, paths.actionsDir,
                        paths.catalogsDir};
    const QFileInfoList actions = QDir(paths.actionsDir).entryInfoList({"*.txt"}, QDir::Files);
    for (const QFileInfo &action : actions)
        watched << action.absoluteFilePath();
    const QFileInfoList catalogs = QDir(paths.catalogsDir).entryInfoList({"*.json"}, QDir::Files);
    for (const QFileInfo &catalog : catalogs)
        watched << catalog.absoluteFilePath();
    watchPaths(m_watcher, watched);
}

void Backend::reload() {
    loadSettings();
    refreshActions();
    m_deps.translator->reload();
    if (!m_keyBusy)
        lookUpKey();
    tidy();
    say(QT_TR_NOOP("Read again"));
}

void Backend::shutDown() {
    m_deps.services->stopRequests();
}

} // namespace fixer
