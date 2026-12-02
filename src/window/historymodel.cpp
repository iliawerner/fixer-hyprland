#include "historymodel.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLocale>
#include <QSet>

#include <algorithm>

#include "jsonc.h"
#include "textutil.h"
#include "watch.h"

namespace fixer {

namespace {

// An entry holds a selection of at most max_input_chars and an answer; a file
// far beyond that is not one of Fixer's and is not read into memory.
constexpr qint64 maxEntryBytes = 16 * 1024 * 1024;
constexpr int maxListLineChars = 200;
constexpr int maxActionChars = 80;

// The first line of a text that has anything on it, as one bounded line.
QString firstLineOf(const QString &text) {
    const QStringList lines = text.split('\n');
    for (const QString &line : lines) {
        const QString one = singleLine(line, maxListLineChars);
        if (!one.isEmpty())
            return one;
    }
    return {};
}

} // namespace

HistoryScan scanHistory(const QString &directory, int limit, const QHash<QString, FileStamp> &known) {
    HistoryScan scan;
    const QDir folder(directory);
    QStringList names = folder.entryList({"*.json"}, QDir::Files);
    // A name starts with the entry's creation time, so sorting the names
    // backwards puts the newest first without opening a file.
    std::sort(names.begin(), names.end(), [](const QString &a, const QString &b) { return a > b; });
    scan.total = int(names.size());
    if (limit > 0 && names.size() > limit)
        names = names.mid(0, limit);

    for (const QString &name : std::as_const(names)) {
        const QFileInfo info(folder.filePath(name));
        const FileStamp stamp{info.size(), info.lastModified().toMSecsSinceEpoch()};
        scan.names << name;
        scan.stamps.insert(name, stamp);
        const auto before = known.constFind(name);
        if (before != known.constEnd() && before.value() == stamp)
            continue;
        // An ordinary file, read up to the limit: nothing that is not one of
        // Fixer's entries is opened or held in memory.
        const std::optional<QByteArray> text = readSmallFile(info.absoluteFilePath(), maxEntryBytes);
        if (!text)
            continue;
        const QJsonDocument document = QJsonDocument::fromJson(*text);
        if (!document.isObject())
            continue;
        Result<HistoryEntry> entry = HistoryEntry::fromJson(document.object());
        if (entry.ok())
            scan.parsed.insert(name, entry.take());
    }
    return scan;
}

QString entryState(const HistoryEntry &entry) {
    switch (entry.status) {
    case EntryStatus::Running:
        return "running";
    case EntryStatus::Succeeded:
        if (!entry.delivery)
            return "done";
        switch (*entry.delivery) {
        case DeliveryOutcome::PasteSent:
            return "pasted";
        case DeliveryOutcome::Copied:
            return "copied";
        case DeliveryOutcome::HistoryOnly:
            return "kept";
        }
        return "done";
    case EntryStatus::Failed:
        return "failed";
    case EntryStatus::Interrupted:
        return "interrupted";
    case EntryStatus::Cancelled:
        return "cancelled";
    }
    return "failed";
}

HistoryModel::HistoryModel(QString directory, Background *background, QObject *parent)
    : QAbstractListModel(parent), m_directory(std::move(directory)), m_background(background) {
    m_debounce.setSingleShot(true);
    m_debounce.setInterval(60);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, [this] { m_debounce.start(); });
    connect(&m_debounce, &QTimer::timeout, this, &HistoryModel::scan);
    m_today = [] { return QDate::currentDate(); };
    m_day = m_today();
    m_dayCheck.setInterval(60 * 1000);
    connect(&m_dayCheck, &QTimer::timeout, this, &HistoryModel::checkDay);
    m_dayCheck.start();
    rearm();
}

void HistoryModel::checkDay() {
    const QDate today = m_today();
    if (today == m_day)
        return;
    m_day = today;
    // What was "today" when the times were written is not any more.
    if (!m_order.isEmpty())
        emit dataChanged(index(0), index(int(m_order.size()) - 1), {TimeRole});
}

void HistoryModel::setToday(std::function<QDate()> today) {
    m_today = std::move(today);
}

void HistoryModel::setLimit(int limit) {
    if (limit == m_limit)
        return;
    m_limit = limit;
    if (m_loaded)
        reload();
}

void HistoryModel::setFormats(const QString &timeFormat, const QString &dateFormat, const QString &detailFormat) {
    if (timeFormat == m_timeFormat && dateFormat == m_dateFormat && detailFormat == m_detailFormat)
        return;
    m_timeFormat = timeFormat;
    m_dateFormat = dateFormat;
    m_detailFormat = detailFormat;
    if (!m_order.isEmpty())
        emit dataChanged(index(0), index(int(m_order.size()) - 1), {TimeRole});
    emit currentChanged();
}

bool HistoryModel::anyRunning() const {
    for (const QString &name : m_order) {
        if (m_entries.value(name).status == EntryStatus::Running)
            return true;
    }
    return false;
}

void HistoryModel::setCurrentRow(int row) {
    const int bounded = m_order.isEmpty() ? -1 : qBound(0, row, int(m_order.size()) - 1);
    if (bounded == m_current)
        return;
    m_current = bounded;
    emit currentRowChanged();
    emit currentChanged();
}

QString HistoryModel::currentId() const {
    if (m_current < 0 || m_current >= m_order.size())
        return {};
    return m_entries.value(m_order.at(m_current)).id;
}

std::optional<HistoryEntry> HistoryModel::entry(const QString &id) const {
    if (id.isEmpty())
        return std::nullopt;
    for (const QString &name : m_order) {
        const auto found = m_entries.constFind(name);
        if (found != m_entries.constEnd() && found->id == id)
            return *found;
    }
    return std::nullopt;
}

QVariantMap HistoryModel::current() const {
    if (m_current < 0 || m_current >= m_order.size())
        return {};
    const HistoryEntry entry = m_entries.value(m_order.at(m_current));
    const QDateTime created = entry.createdAt.toLocalTime();
    return {
        {"id", entry.id},
        {"action", singleLine(entry.action.name, maxActionChars)},
        {"model", singleLine(entry.action.modelName, maxActionChars)},
        {"outcome", entryState(entry)},
        {"stage", entryStageName(entry.stage)},
        {"time", QLocale().toString(created, m_detailFormat)},
        {"created", created},
        {"windowClass", singleLine(entry.windowClass, maxActionChars)},
        {"windowTitle", singleLine(entry.windowTitle, maxListLineChars)},
        {"source", entry.sourceText},
        {"result", entry.result},
        {"error", entry.errorMessage},
        {"prompt", entry.prompt},
        {"sourceChars", codePointCount(entry.sourceText)},
        {"resultChars", codePointCount(entry.result)},
        {"running", entry.status == EntryStatus::Running},
        {"isRetry", !entry.retryOf.isEmpty()},
        {"retryOf", entry.retryOf},
    };
}

void HistoryModel::reload() {
    m_debounce.stop();
    scan();
}

void HistoryModel::move(int rows) {
    setCurrentRow(qMax(m_current, 0) + rows);
}

void HistoryModel::first() {
    setCurrentRow(0);
}

void HistoryModel::last() {
    setCurrentRow(int(m_order.size()) - 1);
}

int HistoryModel::rowOf(const QString &id) const {
    if (id.isEmpty())
        return -1;
    for (int row = 0; row < m_order.size(); ++row) {
        if (m_entries.value(m_order.at(row)).id == id)
            return row;
    }
    return -1;
}

int HistoryModel::rowOfRetry(const QString &retriedId) const {
    if (retriedId.isEmpty())
        return -1;
    for (int row = 0; row < m_order.size(); ++row) {
        if (m_entries.value(m_order.at(row)).retryOf == retriedId)
            return row;
    }
    return -1;
}

int HistoryModel::rowCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : int(m_order.size());
}

QVariant HistoryModel::data(const QModelIndex &index, int role) const {
    if (!index.isValid() || index.row() < 0 || index.row() >= m_order.size())
        return {};
    const auto found = m_entries.constFind(m_order.at(index.row()));
    if (found == m_entries.constEnd())
        return {};
    const HistoryEntry &entry = *found;
    switch (role) {
    case IdRole:
        return entry.id;
    case TimeRole:
        return timeText(entry.createdAt);
    case ActionRole:
        return singleLine(entry.action.name, maxActionChars);
    case OutcomeRole:
        return entryState(entry);
    case FirstLineRole:
        return firstLineOf(entry.sourceText);
    case CreatedRole:
        return entry.createdAt.toLocalTime();
    case WindowClassRole:
        return singleLine(entry.windowClass, maxActionChars);
    case ModelRole:
        return singleLine(entry.action.modelName, maxActionChars);
    case ErrorRole:
        return singleLine(entry.errorMessage, maxListLineChars);
    case ResultLineRole:
        return firstLineOf(entry.result);
    case RunningRole:
        return entry.status == EntryStatus::Running;
    case RetryRole:
        return !entry.retryOf.isEmpty();
    }
    return {};
}

QHash<int, QByteArray> HistoryModel::roleNames() const {
    return {
        {IdRole, "entryId"},
        {TimeRole, "time"},
        {ActionRole, "action"},
        {OutcomeRole, "outcome"},
        {FirstLineRole, "firstLine"},
        {CreatedRole, "created"},
        {WindowClassRole, "windowClass"},
        {ModelRole, "model"},
        {ErrorRole, "error"},
        {ResultLineRole, "resultLine"},
        {RunningRole, "running"},
        {RetryRole, "isRetry"},
    };
}

QString HistoryModel::timeText(const QDateTime &created) const {
    const QDateTime local = created.toLocalTime();
    const bool today = local.date() == m_today();
    return QLocale().toString(local, today ? m_timeFormat : m_dateFormat);
}

void HistoryModel::rearm() {
    // Before the first run there is no history folder; watchPaths() then
    // watches the nearest folder that exists, so the first run shows up too.
    watchPaths(m_watcher, {m_directory});
}

void HistoryModel::scan() {
    if (m_scanning) {
        m_again = true;
        return;
    }
    m_scanning = true;
    const QString directory = m_directory;
    const int limit = m_limit;
    const QHash<QString, FileStamp> known = m_stamps;
    m_background->run<HistoryScan>(
        this, [directory, limit, known] { return scanHistory(directory, limit, known); },
        [this](HistoryScan found) {
            m_scanning = false;
            apply(found);
            rearm();
            if (m_again) {
                m_again = false;
                scan();
            }
        });
}

void HistoryModel::apply(const HistoryScan &scan) {
    const QString keptId = currentId();
    const int keptRow = m_current;
    const QString keptName = m_current >= 0 && m_current < m_order.size() ? m_order.at(m_current) : QString();

    // The rows after this scan: the listed files there is an entry for.
    QStringList order;
    for (const QString &name : scan.names) {
        if (scan.parsed.contains(name) || m_entries.contains(name))
            order << name;
    }
    const QSet<QString> staying(order.constBegin(), order.constEnd());

    // Rows that are gone, from the end so the others keep their numbers.
    for (int row = int(m_order.size()) - 1; row >= 0; --row) {
        if (staying.contains(m_order.at(row)))
            continue;
        beginRemoveRows({}, row, row);
        m_entries.remove(m_order.at(row));
        m_order.removeAt(row);
        endRemoveRows();
    }

    // What is left is in the same order as the new list, so walking the new
    // list finds each new row's place.
    const QSet<QString> before(m_order.constBegin(), m_order.constEnd());
    for (int row = 0; row < order.size(); ++row) {
        if (row < m_order.size() && m_order.at(row) == order.at(row))
            continue;
        beginInsertRows({}, row, row);
        m_order.insert(row, order.at(row));
        m_entries.insert(order.at(row), scan.parsed.value(order.at(row)));
        endInsertRows();
    }

    // Rows whose file changed.
    for (auto changed = scan.parsed.constBegin(); changed != scan.parsed.constEnd(); ++changed) {
        if (!before.contains(changed.key()))
            continue;
        m_entries.insert(changed.key(), changed.value());
        const int row = int(m_order.indexOf(changed.key()));
        if (row >= 0)
            emit dataChanged(index(row), index(row));
    }

    m_stamps = scan.stamps;
    m_total = scan.total;

    // The selection stays with its operation. When that one is gone, the row
    // that took its place is selected; the first look selects the newest.
    int row = rowOf(keptId);
    if (row < 0)
        row = m_order.isEmpty() ? -1 : qBound(0, keptRow, int(m_order.size()) - 1);
    m_current = row;

    emit countChanged();
    // Said only when it is true: a list that is told its row changed scrolls
    // back to it, and a pane that is told its text changed scrolls to the top.
    const bool moved = m_current != keptRow || currentId() != keptId;
    if (moved)
        emit currentRowChanged();
    if (moved || (!keptName.isEmpty() && scan.parsed.contains(keptName)))
        emit currentChanged();
    if (!m_loaded) {
        m_loaded = true;
        emit loadedChanged();
    }
    checkDay();
}

} // namespace fixer
