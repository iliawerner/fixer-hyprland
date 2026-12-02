#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QFileSystemWatcher>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>

#include "background.h"
#include "historymodel.h"
#include "paths.h"
#include "result.h"
#include "services.h"
#include "theme.h"
#include "translator.h"
#include "windowconfig.h"

namespace fixer {

// What the window can do and what it knows besides the list: the state of the
// Gemini key, the actions, the keys of its commands, and the line that says
// what just happened. The QML holds layout and key handling and nothing else;
// every decision is here, where it is tested without a screen.
//
// Nothing here blocks: the keyring, Gemini, the clipboard and other programs
// are reached through WindowServices in the background.
class Backend : public QObject {
    Q_OBJECT
    // "checking" while the keyring is asked, then "missing", "keyring",
    // "environment" (GEMINI_API_KEY) or "unavailable" (the keyring did not
    // answer; keyError says why).
    Q_PROPERTY(QString keyState READ keyState NOTIFY keyChanged)
    // Why the keyring or the last test of the key failed, in the user's
    // language; empty when nothing failed. It is also one of the problems.
    Q_PROPERTY(QString keyError READ keyError NOTIFY keyChanged)
    // How many models the key may use, from the last test; -1 before one.
    Q_PROPERTY(int keyModels READ keyModels NOTIFY keyChanged)
    // The key is being stored or tested right now.
    Q_PROPERTY(bool keyBusy READ keyBusy NOTIFY keyChanged)

    Q_PROPERTY(int actionCount READ actionCount NOTIFY actionsChanged)
    Q_PROPERTY(int enabledActionCount READ enabledActionCount NOTIFY actionsChanged)
    Q_PROPERTY(int actionProblemCount READ actionProblemCount NOTIFY actionsChanged)

    // The line that says what just happened; noticeSerial changes with every
    // new one, so the same text twice is still two notices.
    Q_PROPERTY(QString notice READ notice NOTIFY noticeChanged)
    Q_PROPERTY(bool noticeIsError READ noticeIsError NOTIFY noticeChanged)
    Q_PROPERTY(int noticeSerial READ noticeSerial NOTIFY noticeChanged)

    // What is wrong and stays wrong until it is corrected: a mistake in
    // window.json or config.json, a key two commands share, a catalog that
    // cannot be read, a key that failed its test. Sentences, shown under the
    // status line.
    Q_PROPERTY(QStringList problems READ problems NOTIFY problemsChanged)

    // command name → its key sequences, for the window's Shortcuts. No
    // sequence appears twice, and none of the fixed keys appears at all.
    Q_PROPERTY(QVariantMap keys READ keys NOTIFY settingsChanged)
    // Every command for the help: {name, keys: "j, Down", description}.
    Q_PROPERTY(QVariantList commands READ commands NOTIFY settingsChanged)
    // The files Fixer reads, for the help: {label, path}.
    Q_PROPERTY(QVariantList files READ files CONSTANT)
    Q_PROPERTY(QString version READ version CONSTANT)

public:
    struct Deps {
        Paths paths;
        WindowServices *services = nullptr;
        Background *background = nullptr;
        Theme *theme = nullptr;
        Translator *translator = nullptr;
        HistoryModel *history = nullptr;
        QString fixerProgram;   // for `fixer retry`; empty when there is none
        QString version;
    };
    explicit Backend(Deps deps, QObject *parent = nullptr);

    QString keyState() const { return m_keyState; }
    QString keyError() const { return m_keyError; }
    int keyModels() const { return m_keyModels; }
    bool keyBusy() const { return m_keyBusy; }
    int actionCount() const { return m_actionCount; }
    int enabledActionCount() const { return m_enabledActionCount; }
    int actionProblemCount() const { return m_actionProblemCount; }
    QString notice() const { return m_notice; }
    bool noticeIsError() const { return m_noticeIsError; }
    int noticeSerial() const { return m_noticeSerial; }
    QStringList problems() const;
    QVariantMap keys() const { return m_keys; }
    QVariantList commands() const { return m_commands; }
    QVariantList files() const;
    QString version() const { return m_deps.version; }

    // A problem that is not about the settings (the user's own QML did not
    // load). It stays until the window is closed.
    void addProblem(const QString &sentence);

    // ---- What the keys do. They act on the selected operation, except
    // remove(), which is told which one the user said yes to. ----

    Q_INVOKABLE void copyResult();
    Q_INVOKABLE void copySource();
    // Text the user selected in a pane.
    Q_INVOKABLE void copyText(const QString &text);
    // Runs the operation again from its stored source: `fixer retry <id>`,
    // whose result goes to the clipboard and is never pasted.
    Q_INVOKABLE void retry();
    // Whether the selected operation may be deleted now (a running one may
    // not); says why not as a notice.
    Q_INVOKABLE bool canRemove();
    // Deletes the operation with this id: the one the question was asked
    // about, whatever is selected by the time it is answered.
    Q_INVOKABLE void remove(const QString &id);
    Q_INVOKABLE void cancelRun();
    // Stores the key in the keyring and tests it at once.
    Q_INVOKABLE void saveKey(const QString &key);
    Q_INVOKABLE void checkKey();
    Q_INVOKABLE void openActionsFolder();
    Q_INVOKABLE void openConfigFolder();
    // Reads history, the settings, the actions and the key again.
    Q_INVOKABLE void reload();

    // The key a hint shows for a command: its first one, "j" for "J" and "G"
    // for "Shift+G". Empty when the command has no key.
    Q_INVOKABLE QString keyLabel(const QString &command) const;
    // How a key sequence is shown.
    static QString displayKey(const QString &sequence);

    // Called when the window closes: nothing waits for the network after it.
    void shutDown();

signals:
    void keyChanged();
    void actionsChanged();
    void noticeChanged();
    void problemsChanged();
    void settingsChanged();

private:
    void say(const QString &english, bool isError = false);
    void sayError(const Error &error);
    QString describe(const Error &error) const;
    void copy(const QString &text, const QString &done);
    void lookUpKey();
    void startLookup();
    void showFound(const SecretLookup &found);
    void testKey(const QString &key, const QString &source, int serial);
    void setKey(const QString &state, const QString &error, int models, bool busy);
    void loadSettings();
    void assignKeys(const WindowConfig &config);
    void refreshActions();
    void rearm();
    void openFolder(const QString &path);
    void tidy();
    void followRetry();

    Deps m_deps;
    QString m_keyState = "checking";
    QString m_keyError;
    int m_keyModels = -1;
    bool m_keyBusy = false;
    // Every look at the key takes the next number, and only the newest one's
    // answer is used: a slow lookup that started before a save must not
    // overwrite what the save found out.
    int m_keySerial = 0;
    // One lookup at a time: a keyring that waits to be unlocked answers every
    // lookup at once when it is, and a second one in the meantime would only
    // wait beside the first. Asked again while one waits, the answer of that
    // one is not used and a fresh lookup follows it.
    bool m_lookupInFlight = false;
    bool m_lookupAgain = false;
    // What the last test of the key found, and of which key: a fingerprint,
    // never the key. Looking the key up again (F5, another window's save)
    // must not make a key that failed its test look fine, nor forget that a
    // key passed, as long as it is still the same key.
    QString m_testedSource;
    QByteArray m_testedKeyPrint;
    QString m_testedError;
    int m_testedModels = -1;
    int m_actionCount = 0;
    int m_enabledActionCount = 0;
    int m_actionProblemCount = 0;
    QString m_notice;
    bool m_noticeIsError = false;
    int m_noticeSerial = 0;
    QStringList m_settingsProblems;
    QStringList m_catalogProblems;
    QStringList m_otherProblems;
    QVariantMap m_keys;
    QVariantList m_commands;
    QString m_followRetryOf;       // after "again": the operation whose repetition is to be selected
    QTimer m_followTimeout;        // a repetition that never shows up is not waited for forever

    QFileSystemWatcher m_watcher;
    QTimer m_debounce;
    QTimer m_runningPoll;          // while a run is listed as running: is it still alive?
};

} // namespace fixer
