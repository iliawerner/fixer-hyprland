#include "notify.h"

#include <QStandardPaths>

#include <utility>

namespace fixer {

namespace {

// How long a notification helper may take to hand its notice over. The
// helpers answer in milliseconds; the limit only keeps a hung notification
// service from holding the run.
constexpr int settleTimeoutMs = 1500;

// The buttons Omarchy's notifications can show at most.
constexpr int maxActions = 3;

QString urgencyName(Notice::Urgency urgency) {
    switch (urgency) {
    case Notice::Urgency::Low: return "low";
    case Notice::Urgency::Normal: return "normal";
    case Notice::Urgency::Critical: return "critical";
    }
    return "normal";
}

// The options both helpers spell alike: urgency, timeout and the id to
// replace. A timeout of -1 is left out so the notification service decides.
QStringList commonOptions(const Notice &notice, quint32 replaceId) {
    QStringList arguments{"-u", urgencyName(notice.urgency)};
    if (notice.timeoutMs != -1)
        arguments << "-t" << QString::number(notice.timeoutMs);
    if (replaceId != 0)
        arguments << "-r" << QString::number(replaceId);
    // -p prints the new notification's id, which the next notice replaces.
    arguments << "-p";
    return arguments;
}

// Waits for the helper that is still handing over the previous notice and
// returns the id it printed, or 0 when it printed none. `delivered` becomes
// whether that helper succeeded and is left alone when nothing was pending. A
// helper that failed is not an error of the run; flush() only reports it.
quint32 settle(std::unique_ptr<RunningProcess> &pending, bool &delivered) {
    if (!pending)
        return 0;
    const ProcessResult result = pending->wait(settleTimeoutMs);
    pending.reset();
    delivered = result.succeeded();
    if (!delivered)
        return 0;
    bool ok = false;
    const quint32 id = QString::fromUtf8(result.output).trimmed().toUInt(&ok);
    return ok ? id : 0;
}

// Starts the helper and does not wait for it, so the notice never delays the
// request.
std::unique_ptr<RunningProcess> launch(ProcessRunner &runner, const QString &program, const QStringList &arguments) {
    ProcessSpec spec;
    spec.program = program;
    spec.arguments = arguments;
    spec.timeoutMs = settleTimeoutMs;
    return runner.start(spec);
}

// Omarchy's helper reads its options up to the first word that is not one,
// and that word is the headline. A headline that is itself an option word
// ("-p", "--urgency=low") would be taken for one, and so would a body that
// is. An action can be named anything, so a leading dash becomes the hyphen
// U+2010, which looks the same and is never an option.
QString notAnOption(QString text) {
    if (text.startsWith('-'))
        text[0] = QChar(0x2010);
    return text;
}

// Keeps the last known id when the newest helper printed none: the
// notification it replaced keeps its id, so replacing it again still works.
void remember(quint32 &lastId, quint32 settledId) {
    if (settledId != 0)
        lastId = settledId;
}

} // namespace

OmarchyNotifier::OmarchyNotifier(ProcessRunner &runner, QString program)
    : m_runner(runner), m_program(std::move(program)) {}

OmarchyNotifier::~OmarchyNotifier() { flush(); }

void OmarchyNotifier::show(const Notice &notice) {
    remember(m_lastId, settlePending());
    m_pending = launch(m_runner, m_program, arguments(notice, m_lastId));
    // Not known yet; settlePending() corrects it once the helper has ended.
    m_lastDelivered = m_pending != nullptr;
}

bool OmarchyNotifier::flush() {
    remember(m_lastId, settlePending());
    return m_lastDelivered;
}

quint32 OmarchyNotifier::settlePending() { return settle(m_pending, m_lastDelivered); }

QStringList OmarchyNotifier::arguments(const Notice &notice, quint32 replaceId) {
    QStringList arguments{"--app-name", "Fixer"};
    arguments << commonOptions(notice, replaceId);
    if (notice.transient)
        arguments << "--transient";
    arguments << notAnOption(notice.headline);
    if (!notice.body.isEmpty())
        arguments << notAnOption(notice.body);
    // The shell runs a button's command word by word, so each word is its own
    // argument after the label.
    for (const NoticeAction &action : notice.actions.mid(0, maxActions))
        arguments << "--action" << action.label << action.command;
    return arguments;
}

DesktopNotifier::DesktopNotifier(ProcessRunner &runner, QString program)
    : m_runner(runner), m_program(std::move(program)) {}

DesktopNotifier::~DesktopNotifier() { flush(); }

void DesktopNotifier::show(const Notice &notice) {
    remember(m_lastId, settlePending());
    m_pending = launch(m_runner, m_program, arguments(notice, m_lastId));
    m_lastDelivered = m_pending != nullptr;
}

bool DesktopNotifier::flush() {
    remember(m_lastId, settlePending());
    return m_lastDelivered;
}

quint32 DesktopNotifier::settlePending() { return settle(m_pending, m_lastDelivered); }

QStringList DesktopNotifier::arguments(const Notice &notice, quint32 replaceId) {
    QStringList arguments{"-a", "Fixer"};
    arguments << commonOptions(notice, replaceId);
    if (notice.transient)
        arguments << "-e";
    // "--" keeps a headline that starts with a dash from being read as an
    // option. Buttons are dropped: notify-send would have to stay alive to
    // hear a click.
    arguments << "--" << notice.headline;
    if (!notice.body.isEmpty())
        arguments << notice.body;
    return arguments;
}

std::unique_ptr<Notifier> makeNotifier(ProcessRunner &runner) {
    if (!QStandardPaths::findExecutable("omarchy-notification-send").isEmpty())
        return std::make_unique<OmarchyNotifier>(runner);
    if (!QStandardPaths::findExecutable("notify-send").isEmpty())
        return std::make_unique<DesktopNotifier>(runner);
    return std::make_unique<NullNotifier>();
}

} // namespace fixer
