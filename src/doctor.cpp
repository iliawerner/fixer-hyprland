#include "doctor.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QStandardPaths>

#include <optional>

#include "actions.h"
#include "config.h"
#include "localizer.h"
#include "lock.h"
#include "textutil.h"
#include "windowconfig.h"

namespace fixer {

namespace {

// The columns of `fixer doctor`: the level word, the check id and a
// separating space, so every message and every hint starts in column 24.
constexpr int levelColumns = 9;
constexpr int idColumns = 14;
const QString hintIndent = QString(levelColumns + idColumns + 1, ' ');

QString levelName(CheckLevel level) {
    switch (level) {
    case CheckLevel::Ok:
        return "ok";
    case CheckLevel::Warning:
        return "warning";
    case CheckLevel::Problem:
        return "problem";
    }
    return "problem";
}

DoctorCheck check(const QString &id, CheckLevel level, const QString &message, const QString &hint = {}) {
    return DoctorCheck{id, level, message, hint};
}

// The folders of PATH as `environment` has it. Empty entries are dropped,
// and an empty result must never reach QStandardPaths::findExecutable(),
// which would then search the PATH of this process instead.
QStringList searchFolders(const QProcessEnvironment &environment) {
    return environment.value("PATH").split(QDir::listSeparator(), Qt::SkipEmptyParts);
}

bool hasProgram(const QString &program, const QStringList &folders) {
    return !folders.isEmpty() && !QStandardPaths::findExecutable(program, folders).isEmpty();
}

void addDesktopChecks(Desktop *desktop, QList<DoctorCheck> &checks) {
    if (!desktop)
        return;
    for (const DesktopCheck &found : desktop->diagnose())
        checks << check(found.id, found.level, found.message, found.hint);
}

// Both lines come from one lookup, because a second one could ask the user to
// unlock the keyring twice. The key itself is only looked at, never copied.
void addSecretChecks(SecretStore *secrets, QList<DoctorCheck> &checks) {
    const SecretLookup found = secrets ? secrets->lookup() : SecretLookup{};
    using Source = SecretLookup::Source;

    if (found.source == Source::Environment) {
        checks << check("keyring", CheckLevel::Ok, "Not needed: the key comes from the environment.");
        checks << check("key", CheckLevel::Ok, "The Gemini key comes from GEMINI_API_KEY.");
        return;
    }
    if (found.error) {
        checks << check("keyring", CheckLevel::Problem, found.error->message,
                        "Unlock or install a keyring, or set GEMINI_API_KEY.");
        // Whether a key is stored cannot be known while the keyring does not
        // answer; the keyring line above already says what to do.
        checks << check("key", CheckLevel::Problem, "The Gemini key could not be read because the keyring did not answer.");
        return;
    }
    checks << check("keyring", CheckLevel::Ok, "The keyring answers.");
    if (found.source == Source::Keyring)
        checks << check("key", CheckLevel::Ok, "The Gemini key is in the keyring.");
    else
        checks << check("key", CheckLevel::Problem, "No Gemini API key is set.", "Run fixer key set.");
}

void addConfigCheck(const Paths &paths, QList<DoctorCheck> &checks) {
    QStringList unknown;
    const Result<Config> loaded = Config::load(paths.configFile, &unknown);
    // "No file" only when it loads as such: a file that cannot even be looked
    // for (its folder is a link that leads nowhere) is a problem below.
    if (loaded.ok() && loaded.value().fileMissing) {
        checks << check("config", CheckLevel::Ok, "No config.json: the defaults apply.");
        return;
    }
    if (!loaded.ok())
        checks << check("config", CheckLevel::Problem, loaded.error().message);
    else if (unknown.isEmpty())
        checks << check("config", CheckLevel::Ok, "config.json is valid.");
    // Reported even beside an error: a misspelt key and a bad value of
    // another key are both worth fixing in one go.
    if (!unknown.isEmpty()) {
        // A key is whatever the file holds: shown bounded and on one line.
        QStringList names;
        for (const QString &key : unknown)
            names << singleLine(key, 60);
        checks << check("config", CheckLevel::Warning,
                        QString("config.json has unknown keys: %1.").arg(names.join(", ")),
                        "Remove them or correct their spelling.");
    }
    // One of them may be the retention misspelt. That one is said apart: the
    // default would delete what its owner meant to keep, so nothing is
    // deleted meanwhile, and they should know.
    if (loaded.ok() && !loaded.value().retentionWarning().isEmpty())
        checks << check("config", CheckLevel::Warning, loaded.value().retentionWarning(),
                        "Write the key as retention_days, or remove it.");
}

// The window's settings never stop a run, so a mistake in them is a warning:
// the window says so itself and uses the defaults meanwhile.
void addWindowConfigCheck(const Paths &paths, QList<DoctorCheck> &checks) {
    QStringList unknown;
    const Result<WindowConfig> loaded = WindowConfig::load(paths.windowConfigFile, &unknown);
    if (loaded.ok() && !isThere(paths.windowConfigFile))
        return;
    if (!loaded.ok())
        checks << check("config", CheckLevel::Warning, loaded.error().message,
                        "The window uses the defaults until this is corrected.");
    else if (unknown.isEmpty())
        checks << check("config", CheckLevel::Ok, "window.json is valid.");
    if (!unknown.isEmpty()) {
        QStringList names;
        for (const QString &key : unknown)
            names << singleLine(key, 60);
        checks << check("config", CheckLevel::Warning,
                        QString("window.json has unknown keys: %1.").arg(names.join(", ")),
                        "Remove them or correct their spelling.");
    }
}

// The user's own catalogs. A broken one is ignored in silence everywhere
// else, so this is where its owner learns why their wording does not show.
void addCatalogChecks(const Paths &paths, QList<DoctorCheck> &checks) {
    const qsizetype count =
        QDir(paths.catalogsDir)
            .entryList({"*.json"}, QDir::Files | QDir::Dirs | QDir::System | QDir::NoDotAndDotDot)
            .size();
    if (count == 0)
        return;
    const QStringList problems = userCatalogProblems(paths.catalogsDir);
    for (const QString &problem : problems)
        checks << check("texts", CheckLevel::Warning, problem, "Until it is corrected, Fixer's own wording is used.");
    if (problems.isEmpty())
        checks << check("texts", CheckLevel::Ok,
                        count == 1 ? QString("1 catalog of your own in i18n.")
                                   : QString("%1 catalogs of your own in i18n.").arg(count));
}

void addWindowCheck(bool hasWindow, QList<DoctorCheck> &checks) {
    if (hasWindow)
        checks << check("window", CheckLevel::Ok, "The window is installed: fixer open shows it.");
    else
        checks << check("window", CheckLevel::Warning, "This copy of Fixer has no window program.",
                        "fixer history and fixer last show the results.");
}

// One arg() call with every value, so a "%2" inside a file name is not
// replaced again by a later call.
QString problemMessage(const ActionProblem &problem) {
    // A file's name is whatever the folder holds: shown bounded and on one line.
    const QString file = singleLine(problem.file, 80);
    if (problem.line > 0)
        return QString("%1, line %2: %3").arg(file, QString::number(problem.line), problem.message);
    return QString("%1: %2").arg(file, problem.message);
}

// Only lists: ensureFirstRun() is left to the commands that change things,
// because the doctor creates no file.
void addActionChecks(const Paths &paths, QList<DoctorCheck> &checks) {
    const ActionStore::Listing listing = ActionStore(paths.actionsDir).list();
    if (listing.actions.isEmpty() && listing.problems.isEmpty()) {
        checks << check("actions", CheckLevel::Warning, "There are no actions yet.",
                        "Run fixer actions to create the first one.");
        return;
    }
    qsizetype enabled = 0;
    for (const Action &action : listing.actions)
        enabled += action.enabled ? 1 : 0;
    checks << check("actions", CheckLevel::Ok,
                    QString("%1 actions, %2 enabled.").arg(listing.actions.size()).arg(enabled));
    for (const ActionProblem &problem : listing.problems)
        checks << check("actions", CheckLevel::Warning, problemMessage(problem));
}

void addNotificationCheck(const QProcessEnvironment &environment, QList<DoctorCheck> &checks) {
    const QStringList folders = searchFolders(environment);
    if (hasProgram("omarchy-notification-send", folders))
        checks << check("notifications", CheckLevel::Ok, "Notifications through omarchy-notification-send, with buttons.");
    else if (hasProgram("notify-send", folders))
        checks << check("notifications", CheckLevel::Ok, "Notifications through notify-send, without buttons.");
    else
        checks << check("notifications", CheckLevel::Warning, "No notification program was found.", "Install libnotify.");
}

void addRunCheck(const Paths &paths, QList<DoctorCheck> &checks) {
    const std::optional<RunInfo> running = runningRun(paths);
    if (running)
        checks << check("run", CheckLevel::Ok,
                        QString("A run is in progress: %1.").arg(singleLine(running->actionName, 80)));
    else
        checks << check("run", CheckLevel::Ok, "No run is in progress.");
}

} // namespace

bool DoctorReport::ok() const {
    for (const DoctorCheck &found : checks) {
        if (found.level == CheckLevel::Problem)
            return false;
    }
    return true;
}

QStringList DoctorReport::lines() const {
    QStringList output;
    for (const DoctorCheck &found : checks) {
        output << levelName(found.level).leftJustified(levelColumns) + found.id.leftJustified(idColumns) + " "
                      + found.message;
        if (!found.hint.isEmpty())
            output << hintIndent + found.hint;
    }
    output << (ok() ? QString("Fixer is ready. Run fixer binds for the hotkey lines.")
                    : QString("Fix the problems above, then run fixer doctor again."));
    return output;
}

QJsonObject DoctorReport::toJson() const {
    QJsonArray list;
    for (const DoctorCheck &found : checks) {
        list.append(QJsonObject{
            {"id", found.id},
            {"level", levelName(found.level)},
            {"message", found.message},
            {"hint", found.hint},
        });
    }
    return QJsonObject{{"ok", ok()}, {"checks", list}};
}

DoctorReport runDoctor(const DoctorDeps &deps) {
    DoctorReport report;
    addDesktopChecks(deps.desktop, report.checks);
    addSecretChecks(deps.secrets, report.checks);
    addConfigCheck(deps.paths, report.checks);
    addWindowConfigCheck(deps.paths, report.checks);
    addCatalogChecks(deps.paths, report.checks);
    addActionChecks(deps.paths, report.checks);
    addNotificationCheck(deps.environment, report.checks);
    addWindowCheck(deps.hasWindow, report.checks);
    addRunCheck(deps.paths, report.checks);
    return report;
}

} // namespace fixer
