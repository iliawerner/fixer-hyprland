#pragma once

#include <QList>
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>

#include <memory>

#include "process.h"

namespace fixer {

// A button: its label and the command it runs, already split into words. The
// words are Fixer's own literals and ids, never text from the user or a server.
struct NoticeAction {
    QString label;
    QStringList command;
};

// One state of the run's notification. Neither line ever contains the
// selection or the result: a notification can be seen on a shared screen or in
// a recording. Text that came from a tool or a server goes through
// singleLine() first.
struct Notice {
    enum class Urgency { Low, Normal, Critical };
    QString headline;
    QString body;
    Urgency urgency = Urgency::Low;
    int timeoutMs = -1;     // -1: the notification service decides; 0: stays until dismissed
    bool transient = true;  // not kept in the notification history
    QList<NoticeAction> actions;   // at most three; ignored where buttons are not supported
};

// The run's single notification. Each show() replaces what the previous one
// displayed. show() returns at once: the helper program is started and not
// waited for, so a notification never delays the request. flush() waits for
// the last one to be handed over and must be called before the process exits.
// A notification that cannot be shown is never an error of the run.
class Notifier {
public:
    virtual ~Notifier() = default;

    virtual void show(const Notice &notice) = 0;
    // Returns false only when the most recent show() is known to have failed:
    // the helper is missing, exited with an error or did not finish in time.
    // True when it was handed over, and when there was nothing to hand over.
    virtual bool flush() = 0;
    virtual bool supportsActions() const = 0;
};

// Omarchy: `omarchy-notification-send --app-name Fixer -u <urgency> -t <ms>
// [-r <id>] -p [--transient] <headline> [<body>] [--action <label> <program>
// <words...>]...`. -p prints the notification id, which the next show() passes
// as -r to replace it. The shell runs a button's command itself, so no process
// has to stay alive for the buttons. The helper has no "--" that ends its
// options, so a headline or body that begins with a dash is passed with the
// hyphen U+2010 in its place: an action named "-p" must not become an option.
class OmarchyNotifier final : public Notifier {
public:
    explicit OmarchyNotifier(ProcessRunner &runner, QString program = "omarchy-notification-send");
    ~OmarchyNotifier() override;

    void show(const Notice &notice) override;
    bool flush() override;
    bool supportsActions() const override { return true; }

    // The argument list for a notice, replacing `replaceId` when it is not 0.
    static QStringList arguments(const Notice &notice, quint32 replaceId);

private:
    quint32 settlePending();
    bool m_lastDelivered = true;   // whether the helper of the most recent show() succeeded

    ProcessRunner &m_runner;
    QString m_program;
    std::unique_ptr<RunningProcess> m_pending;
    quint32 m_lastId = 0;
};

// Any other desktop: `notify-send -a Fixer -u <urgency> -t <ms> [-r <id>] -p
// [-e] <headline> [<body>]`. No buttons: notify-send would have to stay alive
// to hear a click.
class DesktopNotifier final : public Notifier {
public:
    explicit DesktopNotifier(ProcessRunner &runner, QString program = "notify-send");
    ~DesktopNotifier() override;

    void show(const Notice &notice) override;
    bool flush() override;
    bool supportsActions() const override { return false; }

    static QStringList arguments(const Notice &notice, quint32 replaceId);

private:
    quint32 settlePending();
    bool m_lastDelivered = true;   // whether the helper of the most recent show() succeeded

    ProcessRunner &m_runner;
    QString m_program;
    std::unique_ptr<RunningProcess> m_pending;
    quint32 m_lastId = 0;
};

// Shows nothing. For `--quiet`, and where no notification program exists.
// flush() says so: a notice it was given was not handed to anyone.
class NullNotifier final : public Notifier {
public:
    void show(const Notice &) override { m_dropped = true; }
    bool flush() override { return !m_dropped; }
    bool supportsActions() const override { return false; }

private:
    bool m_dropped = false;
};

// Omarchy's helper when it is on PATH, else notify-send, else nothing.
std::unique_ptr<Notifier> makeNotifier(ProcessRunner &runner);

} // namespace fixer
