#pragma once

#include <QDateTime>
#include <QJsonObject>
#include <QList>
#include <QString>

#include <optional>

#include "clock.h"
#include "result.h"
#include "types.h"

namespace fixer {

// The action as it was when the run started. A later edit of the action file
// does not change what history says ran, and `fixer retry` runs this snapshot.
struct ActionSnapshot {
    QString file;            // the action's file name without ".txt"
    QString id;              // the action's UUID when it has one
    QString name;
    QString promptTemplate;  // the prompt before {text} was filled in
    QString modelName;       // the model actually used
    OutputMode outputMode = OutputMode::Replace;
};

// One operation, stored as one JSON file. Field names and stored values match
// the Mac version wherever both have the field (docs/ARCHITECTURE.md lists the
// JSON exactly). The entry holds the user's text: files are 0600 in a 0700
// folder, and nothing here is ever logged.
struct HistoryEntry {
    QString id;                // lower-case UUID
    QDateTime createdAt;       // UTC
    QDateTime updatedAt;       // UTC; set by HistoryStore::save()
    ActionSnapshot action;
    QString windowClass;
    QString windowTitle;
    QString sourceText;        // the selection; empty when the action read none
    QString prompt;            // after {text} was filled in; empty until it is built
    QString result;            // what was (or would have been) delivered; the raw partial answer when incomplete; empty until there is one
    QString errorMessage;      // Error::message of the failure, with Hyprland's answer appended for a rejected key; empty when there was none
    EntryStatus status = EntryStatus::Running;
    EntryStage stage = EntryStage::Capture;
    std::optional<DeliveryOutcome> delivery;
    QString retryOf;           // the id of the entry this one repeats
    qint64 pid = 0;            // the process that owns a running entry

    bool isFinished() const { return status != EntryStatus::Running; }

    QJsonObject toJson() const;
    // HistoryRead when a required field is missing or has the wrong type.
    static Result<HistoryEntry> fromJson(const QJsonObject &object);
};

// The folder of history entries, ~/.local/state/fixer/history/.
//
// A file is named <createdAt as yyyyMMddTHHmmsszzzZ>-<id>.json, so names sort
// by time and nothing has to be opened to find the newest. Every write
// replaces the file atomically. The methods a run depends on are virtual so a
// test can make the disk fail at a chosen step.
class HistoryStore {
public:
    HistoryStore(QString directory, Clock &clock);
    virtual ~HistoryStore() = default;

    QString directory() const { return m_directory; }

    // A new running entry: fresh id, createdAt and updatedAt now, this
    // process's pid. Nothing is written until save().
    HistoryEntry begin() const;

    // Writes the entry, setting updatedAt. Creates the folder (0700) when
    // needed; the file is 0600. HistoryWrite on any failure.
    virtual VoidResult save(HistoryEntry &entry);

    // The entry with this id, or the only one whose id starts with it.
    // HistoryRead when there is none, several match, or the file is damaged.
    virtual Result<HistoryEntry> load(const QString &idOrPrefix) const;

    // Newest first; `limit` 0 means all. Files that cannot be read are skipped.
    virtual QList<HistoryEntry> list(int limit = 0) const;
    std::optional<HistoryEntry> latest() const;
    std::optional<HistoryEntry> latestWithResult() const;

    // Deletes the entry with exactly this id. HistoryRead when there is none,
    // HistoryWrite when the file cannot be deleted.
    virtual VoidResult remove(const QString &id);

    // Deletes finished entries last updated more than `retentionDays` ago; 0
    // keeps everything. Running entries are never deleted here. Returns how
    // many were deleted.
    virtual int purgeExpired(int retentionDays);

    // An entry still marked running belongs to a process that died, unless it
    // is the entry of the run that holds the lock right now (`liveId`, empty
    // when no run is alive). Marks the others interrupted. Only the newest
    // entries are looked at, which is enough because this runs at every start.
    // Returns how many were marked.
    virtual int markInterrupted(const QString &liveId);

    // `fixer history clear`: deletes every finished entry. Returns the count.
    virtual Result<int> clearFinished();

protected:
    QString fileNameFor(const HistoryEntry &entry) const;

    QString m_directory;
    Clock &m_clock;
};

} // namespace fixer
