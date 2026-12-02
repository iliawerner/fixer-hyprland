#include "history.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QJsonValue>

#include <algorithm>
#include <functional>
#include <utility>

#include "paths.h"
#include "textutil.h"

namespace fixer {

namespace {

const char *const writeMessage = "The history entry could not be written.";
const char *const readMessage = "The history entry could not be read.";

// markInterrupted() runs at the start of every run and of `fixer last` and
// `fixer history`, so a running entry left by a dead process is found while it
// is still among the newest; looking further would only cost time.
constexpr int interruptedScanLimit = 50;

// A file name is <yyyyMMddTHHmmsszzzZ>-<id>.json: 19 characters of time, a
// dash, the id and the extension.
constexpr int timePartLength = 19;
constexpr int idStart = timePartLength + 1;
const QLatin1String extension(".json");

constexpr int maxDetailChars = 200;
constexpr int maxIdChars = 80;

Error readError(const QString &detail) {
    return Error{ErrorCode::HistoryRead, readMessage, detail};
}

Error writeError(const Error &cause) {
    return Error{ErrorCode::HistoryWrite, writeMessage,
                 singleLine(cause.message + " " + cause.detail, maxDetailChars)};
}

// An id as the person typed it, safe to repeat in one line of a message.
QString shownId(const QString &id) {
    return singleLine(id, maxIdChars);
}

QString isoDate(const QDateTime &time) {
    return time.toUTC().toString(Qt::ISODateWithMs);
}

void insertIfNotEmpty(QJsonObject &object, const char *key, const QString &value) {
    if (!value.isEmpty())
        object.insert(QLatin1String(key), value);
}

// Reads the keys of one JSON object and remembers the first one that is
// missing or of the wrong kind, so fromJson() reads as a list of fields and
// reports one precise reason.
class FieldReader {
public:
    explicit FieldReader(const QJsonObject &object, QString prefix = {})
        : m_object(object), m_prefix(std::move(prefix)) {}

    QString requiredString(const char *key) {
        const QJsonValue value = m_object.value(QLatin1String(key));
        if (!value.isString()) {
            fail(key, value.isUndefined() ? "missing" : "not a string");
            return {};
        }
        return value.toString();
    }

    // An optional key may be absent; when it is present it must still be a
    // string, because anything else means the file is not what we wrote.
    QString optionalString(const char *key) {
        const QJsonValue value = m_object.value(QLatin1String(key));
        if (value.isUndefined() || value.isNull())
            return {};
        if (!value.isString()) {
            fail(key, "not a string");
            return {};
        }
        return value.toString();
    }

    QDateTime requiredDate(const char *key) {
        const QString text = requiredString(key);
        if (!m_failure.isEmpty())
            return {};
        const QDateTime time = QDateTime::fromString(text, Qt::ISODateWithMs);
        if (!time.isValid()) {
            fail(key, "not an ISO 8601 date");
            return {};
        }
        return time.toUTC();
    }

    QJsonObject requiredObject(const char *key) {
        const QJsonValue value = m_object.value(QLatin1String(key));
        if (!value.isObject()) {
            fail(key, value.isUndefined() ? "missing" : "not an object");
            return {};
        }
        return value.toObject();
    }

    std::optional<QJsonObject> optionalObject(const char *key) {
        const QJsonValue value = m_object.value(QLatin1String(key));
        if (value.isUndefined() || value.isNull())
            return std::nullopt;
        if (!value.isObject()) {
            fail(key, "not an object");
            return std::nullopt;
        }
        return value.toObject();
    }

    qint64 optionalInteger(const char *key) {
        const QJsonValue value = m_object.value(QLatin1String(key));
        if (value.isUndefined() || value.isNull())
            return 0;
        if (!value.isDouble()) {
            fail(key, "not a number");
            return 0;
        }
        return value.toInteger();
    }

    // An enum stored by name: the name must be one that types.h knows.
    template <typename Parse>
    auto requiredName(const char *key, Parse parse) -> decltype(parse(QString())) {
        const QString name = requiredString(key);
        if (!m_failure.isEmpty())
            return std::nullopt;
        auto parsed = parse(name);
        if (!parsed)
            fail(key, "an unknown name");
        return parsed;
    }

    void failWith(const QString &failure) {
        if (m_failure.isEmpty())
            m_failure = failure;
    }

    QString failure() const { return m_failure; }

private:
    void fail(const char *key, const char *reason) {
        failWith(QString("The key %1%2 is %3.").arg(m_prefix, QLatin1String(key), QLatin1String(reason)));
    }

    QJsonObject m_object;
    QString m_prefix;
    QString m_failure;
};

QJsonObject actionToJson(const ActionSnapshot &action) {
    QJsonObject object;
    object.insert("file", action.file);
    insertIfNotEmpty(object, "id", action.id);
    object.insert("name", action.name);
    object.insert("promptTemplate", action.promptTemplate);
    object.insert("modelName", action.modelName);
    object.insert("outputMode", outputModeMacName(action.outputMode));
    return object;
}

void readAction(const QJsonObject &object, ActionSnapshot &action, FieldReader &outer) {
    FieldReader reader(object, "action.");
    action.file = reader.optionalString("file");
    action.id = reader.optionalString("id");
    action.name = reader.requiredString("name");
    action.promptTemplate = reader.requiredString("promptTemplate");
    action.modelName = reader.requiredString("modelName");
    if (const auto mode = reader.requiredName("outputMode", outputModeFromName))
        action.outputMode = *mode;
    outer.failWith(reader.failure());
}

void readSource(const QJsonObject &object, HistoryEntry &entry, FieldReader &outer) {
    FieldReader reader(object, "source.");
    entry.windowClass = reader.optionalString("windowClass");
    entry.windowTitle = reader.optionalString("windowTitle");
    outer.failWith(reader.failure());
}

// The id part of a history file name, or nothing when the name is not one of
// ours (a temporary file of QSaveFile, something the user put there).
std::optional<QString> idFromFileName(const QString &name) {
    if (!name.endsWith(extension) || name.size() <= idStart + extension.size() || name.at(timePartLength) != '-')
        return std::nullopt;
    return name.mid(idStart, name.size() - idStart - extension.size());
}

Result<HistoryEntry> readEntryFile(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return readError(singleLine(file.errorString(), maxDetailChars));
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError)
        return readError(singleLine(parseError.errorString(), maxDetailChars));
    if (!document.isObject())
        return readError("The file does not hold a JSON object.");
    return HistoryEntry::fromJson(document.object());
}

} // namespace

QJsonObject HistoryEntry::toJson() const {
    QJsonObject object;
    object.insert("id", id);
    object.insert("createdAt", isoDate(createdAt));
    object.insert("updatedAt", isoDate(updatedAt));
    object.insert("action", actionToJson(action));

    QJsonObject source;
    insertIfNotEmpty(source, "windowClass", windowClass);
    insertIfNotEmpty(source, "windowTitle", windowTitle);
    if (!source.isEmpty())
        object.insert("source", source);

    // Always written, so a reader can tell "nothing was selected" from an
    // entry that lost its text.
    object.insert("sourceText", sourceText);
    insertIfNotEmpty(object, "prompt", prompt);
    insertIfNotEmpty(object, "result", result);
    insertIfNotEmpty(object, "errorMessage", errorMessage);
    object.insert("status", entryStatusName(status));
    object.insert("stage", entryStageName(stage));
    if (delivery)
        object.insert("delivery", deliveryOutcomeName(*delivery));
    insertIfNotEmpty(object, "retryOf", retryOf);
    object.insert("pid", pid);
    return object;
}

Result<HistoryEntry> HistoryEntry::fromJson(const QJsonObject &object) {
    HistoryEntry entry;
    FieldReader reader(object);
    entry.id = reader.requiredString("id");
    if (reader.failure().isEmpty() && entry.id.isEmpty())
        reader.failWith("The key id is empty.");
    entry.createdAt = reader.requiredDate("createdAt");
    entry.updatedAt = reader.requiredDate("updatedAt");
    const QJsonObject action = reader.requiredObject("action");
    if (reader.failure().isEmpty())
        readAction(action, entry.action, reader);
    if (const auto source = reader.optionalObject("source"))
        readSource(*source, entry, reader);
    entry.sourceText = reader.optionalString("sourceText");
    entry.prompt = reader.optionalString("prompt");
    entry.result = reader.optionalString("result");
    entry.errorMessage = reader.optionalString("errorMessage");
    if (const auto status = reader.requiredName("status", entryStatusFromName))
        entry.status = *status;
    if (const auto stage = reader.requiredName("stage", entryStageFromName))
        entry.stage = *stage;
    const QString delivery = reader.optionalString("delivery");
    if (!delivery.isEmpty()) {
        entry.delivery = deliveryOutcomeFromName(delivery);
        if (!entry.delivery)
            reader.failWith("The key delivery is an unknown name.");
    }
    entry.retryOf = reader.optionalString("retryOf");
    entry.pid = reader.optionalInteger("pid");

    if (!reader.failure().isEmpty())
        return readError(reader.failure());
    return entry;
}

HistoryStore::HistoryStore(QString directory, Clock &clock)
    : m_directory(std::move(directory)), m_clock(clock) {}

HistoryEntry HistoryStore::begin() const {
    HistoryEntry entry;
    entry.id = newUuid();
    entry.createdAt = m_clock.now().toUTC();
    entry.updatedAt = entry.createdAt;
    entry.pid = QCoreApplication::applicationPid();
    return entry;
}

QString HistoryStore::fileNameFor(const HistoryEntry &entry) const {
    // The T is quoted so it can never be taken for a format letter.
    return entry.createdAt.toUTC().toString("yyyyMMdd'T'HHmmsszzz") + "Z-" + entry.id + extension;
}

VoidResult HistoryStore::save(HistoryEntry &entry) {
    // The id becomes part of a file name: one that could leave the folder,
    // or an entry without a creation time, is refused rather than written.
    if (entry.id.isEmpty() || entry.id.contains('/') || entry.id.startsWith('.') || !entry.createdAt.isValid())
        return Error{ErrorCode::HistoryWrite, writeMessage, "The entry has no valid id or creation time."};

    const QDateTime previousUpdate = entry.updatedAt;
    entry.updatedAt = m_clock.now().toUTC();

    const VoidResult folder = ensurePrivateDirectory(m_directory);
    if (!folder.ok()) {
        entry.updatedAt = previousUpdate;
        return writeError(folder.error());
    }
    const QByteArray json = QJsonDocument(entry.toJson()).toJson(QJsonDocument::Indented);
    const VoidResult written = writeFileAtomically(m_directory + "/" + fileNameFor(entry), json, true);
    if (!written.ok()) {
        // What the caller holds must keep describing what is on disk.
        entry.updatedAt = previousUpdate;
        return writeError(written.error());
    }
    return success();
}

namespace {

// History file names, newest first: the time at the start of each name makes
// a reverse sort a sort by creation time.
QStringList fileNamesNewestFirst(const QString &directory) {
    QStringList names;
    const QStringList found = QDir(directory).entryList({"*" + QString(extension)}, QDir::Files);
    for (const QString &name : found)
        if (idFromFileName(name))
            names << name;
    std::sort(names.begin(), names.end(), std::greater<QString>());
    return names;
}

} // namespace

Result<HistoryEntry> HistoryStore::load(const QString &idOrPrefix) const {
    if (idOrPrefix.isEmpty())
        return Error{ErrorCode::HistoryRead, "A history entry id is needed.", {}};

    QStringList matches;
    for (const QString &name : fileNamesNewestFirst(m_directory)) {
        const QString id = *idFromFileName(name);
        if (id.compare(idOrPrefix, Qt::CaseInsensitive) == 0) {
            // A full id wins even when it is also the prefix of another id.
            matches = QStringList{name};
            break;
        }
        if (id.startsWith(idOrPrefix, Qt::CaseInsensitive))
            matches << name;
    }

    if (matches.isEmpty())
        return Error{ErrorCode::HistoryRead, QString("There is no history entry %1.").arg(shownId(idOrPrefix)), {}};
    if (matches.size() > 1)
        return Error{ErrorCode::HistoryRead,
                     QString("Several history entries start with %1.").arg(shownId(idOrPrefix)), {}};

    Result<HistoryEntry> entry = readEntryFile(m_directory + "/" + matches.first());
    if (!entry.ok())
        return Error{ErrorCode::HistoryRead,
                     QString("The history entry %1 could not be read.").arg(*idFromFileName(matches.first())),
                     entry.error().detail};
    return entry;
}

QList<HistoryEntry> HistoryStore::list(int limit) const {
    QList<HistoryEntry> entries;
    for (const QString &name : fileNamesNewestFirst(m_directory)) {
        if (limit > 0 && entries.size() >= limit)
            break;
        Result<HistoryEntry> entry = readEntryFile(m_directory + "/" + name);
        // A damaged file must not hide the rest of the history.
        if (entry.ok())
            entries << entry.take();
    }
    return entries;
}

std::optional<HistoryEntry> HistoryStore::latest() const {
    const QList<HistoryEntry> entries = list(1);
    if (entries.isEmpty())
        return std::nullopt;
    return entries.first();
}

std::optional<HistoryEntry> HistoryStore::latestWithResult() const {
    for (const HistoryEntry &entry : list())
        if (!entry.result.isEmpty())
            return entry;
    return std::nullopt;
}

VoidResult HistoryStore::remove(const QString &id) {
    for (const QString &name : fileNamesNewestFirst(m_directory)) {
        if (*idFromFileName(name) != id)
            continue;
        QFile file(m_directory + "/" + name);
        if (!file.remove())
            return Error{ErrorCode::HistoryWrite, "The history entry could not be deleted.",
                         singleLine(file.errorString(), maxDetailChars)};
        return success();
    }
    return Error{ErrorCode::HistoryRead, QString("There is no history entry %1.").arg(shownId(id)), {}};
}

int HistoryStore::purgeExpired(int retentionDays) {
    if (retentionDays <= 0)
        return 0;
    const QDateTime cutoff = m_clock.now().toUTC().addDays(-retentionDays);
    int deleted = 0;
    for (const QString &name : fileNamesNewestFirst(m_directory)) {
        const QString path = m_directory + "/" + name;
        const Result<HistoryEntry> entry = readEntryFile(path);
        // A file that cannot be read is left for the user to look at: its
        // age and state are unknown.
        if (!entry.ok() || !entry.value().isFinished() || entry.value().updatedAt >= cutoff)
            continue;
        if (QFile::remove(path))
            ++deleted;
    }
    return deleted;
}

int HistoryStore::markInterrupted(const QString &liveId) {
    int marked = 0;
    const QStringList names = fileNamesNewestFirst(m_directory).mid(0, interruptedScanLimit);
    for (const QString &name : names) {
        Result<HistoryEntry> entry = readEntryFile(m_directory + "/" + name);
        if (!entry.ok() || entry.value().isFinished() || entry.value().id == liveId)
            continue;
        HistoryEntry interrupted = entry.take();
        interrupted.status = EntryStatus::Interrupted;
        if (save(interrupted).ok())
            ++marked;
    }
    return marked;
}

Result<int> HistoryStore::clearFinished() {
    int deleted = 0;
    for (const QString &name : fileNamesNewestFirst(m_directory)) {
        QFile file(m_directory + "/" + name);
        const Result<HistoryEntry> entry = readEntryFile(file.fileName());
        // A running entry belongs to a run that may still write to it.
        if (!entry.ok() || !entry.value().isFinished())
            continue;
        if (!file.remove())
            return Error{ErrorCode::HistoryWrite, "The history entry could not be deleted.",
                         singleLine(file.errorString(), maxDetailChars)};
        ++deleted;
    }
    return deleted;
}

} // namespace fixer
