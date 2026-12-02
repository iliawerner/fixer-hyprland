#include "macimport.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QSet>

#include "textutil.h"

namespace fixer {

namespace {

// The Mac version's built-in Dictation action. It has no prompt of its own
// that would make sense here, so it is never imported.
const QString dictationId = "D1C7A710-0000-4000-8000-000000000001";

// The Mac version's defaults for a key that is missing or has the wrong type,
// so an import reads an old settings file the way the Mac version would.
const QString defaultKind = "text";
const QString defaultName = "New action";
const QString defaultPrompt = "Fix grammar and phrasing: {text}";
const QString defaultModel = "models/gemini-3.6-flash";

// A name ends up on one header line and in the report.
constexpr int maxNameChars = 120;
constexpr int maxShownModelChars = 80;
// A UUID is 36 characters; anything much longer is not one.
constexpr int maxIdChars = 64;
constexpr int idCharsInFileName = 8;

// One element of the Mac array, with the defaults already applied.
struct MacEntry {
    int number = 0;            // 1-based position in the array, for problems
    QString kind;
    QString id;
    QString name;
    QString prompt;
    QString model;             // as the Mac gave it, possibly not a valid id
    OutputMode output = OutputMode::Replace;
    bool enabled = true;
};

// What the import will do with one entry, decided before anything is written.
struct PlannedWrite {
    Action action;
    bool update = false;       // replaces an existing file with the same id
};

QString stringOr(const QJsonObject &object, const QString &key, const QString &fallback) {
    const QJsonValue value = object.value(key);
    return value.isString() ? value.toString() : fallback;
}

bool boolOr(const QJsonObject &object, const QString &key, bool fallback) {
    const QJsonValue value = object.value(key);
    return value.isBool() ? value.toBool() : fallback;
}

MacEntry readEntry(const QJsonObject &object, int number) {
    MacEntry entry;
    entry.number = number;
    entry.kind = stringOr(object, "kind", defaultKind);
    entry.id = stringOr(object, "id", {}).trimmed();
    // The name goes on one header line, so line breaks and control
    // characters must not survive into it.
    entry.name = singleLine(stringOr(object, "name", defaultName), maxNameChars);
    if (entry.name.isEmpty())
        entry.name = defaultName;
    entry.prompt = stringOr(object, "promptTemplate", defaultPrompt);
    entry.model = stringOr(object, "modelName", defaultModel);
    entry.output = outputModeFromName(stringOr(object, "outputMode", {})).value_or(OutputMode::Replace);
    entry.enabled = boolOr(object, "isEnabled", true);
    return entry;
}

bool isDictation(const MacEntry &entry) {
    return entry.kind == "dictation" || entry.id.compare(dictationId, Qt::CaseInsensitive) == 0;
}

// The id is written into the action file as the Mac gave it, so it must be
// something that cannot break the header: a UUID's letters, digits and dashes.
bool isUsableId(const QString &id) {
    if (id.size() > maxIdChars)
        return false;
    for (const QChar c : id) {
        const char16_t unit = c.unicode();
        const bool letterOrDigit = (unit >= u'0' && unit <= u'9') || (unit >= u'a' && unit <= u'z')
                                   || (unit >= u'A' && unit <= u'Z');
        if (!letterOrDigit && unit != u'-')
            return false;
    }
    return true;
}

QString reportName(const Action &action) {
    return QString("%1 (%2)").arg(action.name, action.file);
}

QString entryLabel(const MacEntry &entry) {
    return QString("Entry %1 (%2)").arg(entry.number).arg(entry.name);
}

// The file name an entry would get if nothing else had it.
QString baseFileName(const MacEntry &entry) {
    const QString slug = slugify(entry.name);
    if (!slug.isEmpty())
        return slug;
    if (entry.id.isEmpty())
        return "action";
    return "action-" + entry.id.left(idCharsInFileName).toLower();
}

// The base name, or the first of base-2, base-3, … that no file has. Names
// are compared without regard to case, so two files never differ only in it.
QString uniqueFileName(const QString &base, const QSet<QString> &taken) {
    if (!taken.contains(base.toLower()))
        return base;
    for (int suffix = 2;; ++suffix) {
        const QString candidate = QString("%1-%2").arg(base).arg(suffix);
        if (!taken.contains(candidate.toLower()))
            return candidate;
    }
}

// What is already in the folder: every file name, usable or not, so an
// import never writes over one, and the actions by their id.
struct Existing {
    QSet<QString> takenNames;            // lower case
    QHash<QString, Action> byId;         // lower-case id
};

Existing existingActions(const ActionStore &store) {
    Existing existing;
    const ActionStore::Listing listing = store.list();
    for (const Action &action : listing.actions) {
        existing.takenNames.insert(action.file.toLower());
        if (!action.id.isEmpty())
            existing.byId.insert(action.id.toLower(), action);
    }
    for (const ActionProblem &problem : listing.problems)
        existing.takenNames.insert(problem.file.chopped(4).toLower());
    return existing;
}

Action actionFrom(const MacEntry &entry, const QString &file) {
    Action action;
    action.file = file;
    action.name = entry.name;
    action.model = isValidModelId(entry.model) ? entry.model : QString();
    action.output = entry.output;
    action.id = entry.id;
    action.prompt = entry.prompt;
    // This version cannot record a voice, so such an action would only fail
    // at run time; it comes in switched off and is listed for the user.
    action.enabled = entry.enabled && !action.usesVoice();
    return action;
}

// Decides what happens to every entry. Nothing is written here, so an
// unexpected problem halfway through the array leaves the folder untouched.
class ImportPlanner {
public:
    ImportPlanner(const ActionStore &store, bool update, ImportReport &report)
        : m_existing(existingActions(store)), m_update(update), m_report(report) {}

    void consider(const QJsonValue &value, int number) {
        if (!value.isObject()) {
            m_report.problems.append(QString("Entry %1 is not a JSON object.").arg(number));
            return;
        }
        const MacEntry entry = readEntry(value.toObject(), number);
        if (isDictation(entry)) {
            m_report.skippedDictation.append(entry.name);
            return;
        }
        if (!isReadable(entry))
            return;
        if (!entry.id.isEmpty() && m_existing.byId.contains(entry.id.toLower())) {
            considerExisting(entry, m_existing.byId.value(entry.id.toLower()));
            return;
        }
        const QString file = uniqueFileName(baseFileName(entry), m_existing.takenNames);
        m_existing.takenNames.insert(file.toLower());
        plan(entry, file, false);
    }

    QList<PlannedWrite> writes() const { return m_writes; }

private:
    bool isReadable(const MacEntry &entry) {
        if (!isUsableId(entry.id)) {
            m_report.problems.append(entryLabel(entry) + " has an id that is not a UUID.");
            return false;
        }
        if (entry.prompt.trimmed().isEmpty()) {
            m_report.problems.append(entryLabel(entry) + " has an empty prompt.");
            return false;
        }
        if (!entry.id.isEmpty()) {
            const QString key = entry.id.toLower();
            if (m_seenIds.contains(key)) {
                m_report.problems.append(entryLabel(entry) + " repeats the id of an earlier entry.");
                return false;
            }
            m_seenIds.insert(key);
        }
        return true;
    }

    void considerExisting(const MacEntry &entry, const Action &existing) {
        if (!m_update) {
            m_report.unchanged.append(reportName(existing));
            return;
        }
        plan(entry, existing.file, true);
    }

    void plan(const MacEntry &entry, const QString &file, bool update) {
        const Action action = actionFrom(entry, file);
        if (!isValidModelId(entry.model))
            m_report.problems.append(QString("%1: the model \"%2\" is not a valid model id, so the action follows "
                                             "the default model.")
                                         .arg(reportName(action), singleLine(entry.model, maxShownModelChars)));
        m_writes.append(PlannedWrite{action, update});
    }

    Existing m_existing;
    bool m_update = false;
    ImportReport &m_report;
    QSet<QString> m_seenIds;
    QList<PlannedWrite> m_writes;
};

void write(const PlannedWrite &planned, const ActionStore &store, ImportReport &report) {
    const Action &action = planned.action;
    const VoidResult saved = store.save(action, planned.update);
    if (!saved.ok()) {
        report.problems.append(QString("%1 could not be saved: %2").arg(reportName(action), saved.error().message));
        return;
    }
    (planned.update ? report.updated : report.created).append(reportName(action));
    if (action.usesVoice())
        report.disabledVoice.append(reportName(action));
    if (!action.usesSelection())
        report.withoutText.append(reportName(action));
}

QString upperUuid() {
    return newUuid().toUpper();
}

QJsonObject macObject(const Action &action) {
    QJsonObject object;
    object.insert("id", action.id.isEmpty() ? upperUuid() : action.id.toUpper());
    object.insert("kind", "text");
    object.insert("name", action.name);
    // The Mac version keys its shortcuts by this name; a fresh one per
    // action means none of them collides with a shortcut already set there.
    object.insert("shortcutName", upperUuid());
    object.insert("promptTemplate", action.prompt);
    object.insert("modelName", action.model.isEmpty() ? defaultModel : action.model);
    object.insert("outputMode", outputModeMacName(action.output));
    object.insert("isEnabled", action.enabled);
    object.insert("voiceActivationMode", "toggle");
    return object;
}

} // namespace

Result<ImportReport> importMacActions(const QByteArray &json, const ActionStore &store, bool update) {
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(json, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isArray()) {
        const QString detail = parseError.error != QJsonParseError::NoError
                                   ? singleLine(parseError.errorString(), maxShownModelChars)
                                   : QString();
        return Error{ErrorCode::Usage, "The input is not a JSON array of Mac actions.", detail};
    }

    ImportReport report;
    ImportPlanner planner(store, update, report);
    const QJsonArray entries = document.array();
    for (qsizetype index = 0; index < entries.size(); ++index)
        planner.consider(entries.at(index), static_cast<int>(index) + 1);
    for (const PlannedWrite &planned : planner.writes())
        write(planned, store, report);
    return report;
}

QByteArray exportMacActions(const QList<Action> &actions) {
    QJsonArray array;
    for (const Action &action : actions)
        array.append(macObject(action));
    return QJsonDocument(array).toJson(QJsonDocument::Indented);
}

} // namespace fixer
