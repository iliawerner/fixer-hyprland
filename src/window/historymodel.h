#pragma once

#include <QAbstractListModel>
#include <QDate>
#include <QFileSystemWatcher>
#include <QHash>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariantMap>

#include <functional>
#include <optional>

#include "background.h"
#include "history.h"

namespace fixer {

// What tells one version of a file from the next without reading it.
struct FileStamp {
    qint64 size = -1;
    qint64 modifiedMs = 0;
    bool operator==(const FileStamp &other) const { return size == other.size && modifiedMs == other.modifiedMs; }
};

// One look at the history folder.
struct HistoryScan {
    QStringList names;                     // the files that are listed, newest first
    int total = 0;                         // how many entries the folder holds in all
    QHash<QString, FileStamp> stamps;      // of every listed file
    QHash<QString, HistoryEntry> parsed;   // the listed files that are new or changed since `known`
};

// Lists the newest `limit` entries of `directory` and reads the ones whose
// stamp differs from `known`, so that a change costs one file and not the
// whole folder. A file that cannot be read is listed without an entry and is
// tried again only when it changes. Only ordinary files of a sane size are
// opened. Touches nothing but the folder, so it can run on any thread.
HistoryScan scanHistory(const QString &directory, int limit, const QHash<QString, FileStamp> &known);

// The word the window shows for an entry's outcome: "running", "pasted",
// "copied", "kept" (in history only), "done", "failed", "cancelled",
// "interrupted".
QString entryState(const HistoryEntry &entry);

// The operations in history, newest first, for the window's list, and the
// selected one for the panes beside it.
//
// The folder is watched: a run that starts, moves on or ends shows by itself.
// The files are read in the background and only when they changed. The
// selection belongs to an operation, not to a row: when the list changes
// above it, the same operation stays selected.
//
// Everything a role or `current` returns is text Fixer did not write (a
// selection, a model's answer, a window title). It is handed over as it is,
// and the window shows it as plain text. The roles and `current` carry more
// than the built-in window shows, so that a window of the user's own (`fixer
// open --eject`) can show what it likes.
class HistoryModel : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(int count READ count NOTIFY countChanged)
    Q_PROPERTY(int total READ total NOTIFY countChanged)
    Q_PROPERTY(bool loaded READ loaded NOTIFY loadedChanged)
    Q_PROPERTY(bool anyRunning READ anyRunning NOTIFY countChanged)
    // Which row is selected. It changes only when another operation is
    // selected or the selected one moves, so the list can follow it without
    // being pulled back every time a file changes.
    Q_PROPERTY(int currentRow READ currentRow WRITE setCurrentRow NOTIFY currentRowChanged)
    // The selected operation; it also changes when that operation's file does.
    Q_PROPERTY(QVariantMap current READ current NOTIFY currentChanged)

public:
    enum Role {
        IdRole = Qt::UserRole + 1,
        TimeRole,         // "21:14" today, "30 Nov" before
        ActionRole,       // the action's name, one line
        OutcomeRole,      // entryState(); named so because every QML item already has a `state`
        FirstLineRole,    // the first line of the source, one bounded line; empty when there is no source
        // The rest is not shown by the built-in list; it is there for the user's own.
        CreatedRole,      // when it started, as a date in local time
        WindowClassRole,
        ModelRole,
        ErrorRole,        // the error sentence, one bounded line; empty when there was none
        ResultLineRole,   // the first line of the result, one bounded line
        RunningRole,
        RetryRole,        // it repeats an earlier operation
    };

    HistoryModel(QString directory, Background *background, QObject *parent = nullptr);

    // How many of the newest entries are listed.
    void setLimit(int limit);
    // Qt date formats: today's entries, older ones, and the selected one in full.
    void setFormats(const QString &timeFormat, const QString &dateFormat, const QString &detailFormat);

    int count() const { return int(m_order.size()); }
    int total() const { return m_total; }
    bool loaded() const { return m_loaded; }
    bool anyRunning() const;

    int currentRow() const { return m_current; }
    void setCurrentRow(int row);
    // The selected operation: id, action, model, outcome, stage, time (in
    // full, as detail_format writes it), created (a date), windowClass,
    // windowTitle, source, result, error, prompt, sourceChars, resultChars,
    // running, isRetry, retryOf. Empty when nothing is selected.
    QVariantMap current() const;
    QString currentId() const;
    std::optional<HistoryEntry> entry(const QString &id) const;

    // Looks at the folder again now.
    Q_INVOKABLE void reload();
    // Moves the selection; it stops at the ends of the list.
    Q_INVOKABLE void move(int rows);
    Q_INVOKABLE void first();
    Q_INVOKABLE void last();
    Q_INVOKABLE int rowOf(const QString &id) const;
    // The newest operation that repeats the one with this id, or -1.
    int rowOfRetry(const QString &retriedId) const;

    // Writes the times again when the day is not the one they were written
    // on: "21:14" becomes "30 Nov" once it is tomorrow. It is asked every
    // minute, whenever the folder is looked at and when the window gets the
    // focus, rather than timed for midnight: a timer does not count the hours
    // a machine spends asleep, and would fire long after the morning.
    Q_INVOKABLE void checkDay();
    // What day it is; a test names its own.
    void setToday(std::function<QDate()> today);

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

signals:
    void countChanged();
    void loadedChanged();
    void currentRowChanged();
    void currentChanged();

private:
    void scan();
    void apply(const HistoryScan &scan);
    void rearm();
    QString timeText(const QDateTime &created) const;

    QString m_directory;
    Background *m_background;
    int m_limit = 1000;
    QString m_timeFormat = "HH:mm";
    QString m_dateFormat = "d MMM";
    QString m_detailFormat = "d MMMM yyyy, HH:mm:ss";

    QStringList m_order;                      // file names, newest first
    QHash<QString, HistoryEntry> m_entries;   // by file name
    QHash<QString, FileStamp> m_stamps;
    int m_total = 0;
    int m_current = -1;
    bool m_loaded = false;

    QFileSystemWatcher m_watcher;
    QTimer m_debounce;
    std::function<QDate()> m_today;
    QDate m_day;            // the day the times were last written on
    QTimer m_dayCheck;
    bool m_scanning = false;
    bool m_again = false;   // the folder changed while a scan was running
};

} // namespace fixer
