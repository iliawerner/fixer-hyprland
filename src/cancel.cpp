#include "cancel.h"

#include <QSocketNotifier>

#include <cerrno>

#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

namespace fixer {

namespace {

constexpr int watchedSignals[] = {SIGINT, SIGTERM, SIGHUP};
constexpr int watchedSignalCount = 3;

// Everything the signal handler touches is static: a handler has no object.
volatile std::sig_atomic_t signalRaised = 0;
int wakeSockets[2] = {-1, -1};          // [0] is read by the notifier, [1] is written by the handler
struct sigaction previousActions[watchedSignalCount];
const SignalCanceller *activeCanceller = nullptr;

// Only what is allowed inside a signal handler: raise the flag and write one
// byte. errno is put back because the handler may interrupt code that is
// about to read it.
void handleSignal(int) {
    const int savedErrno = errno;
    signalRaised = 1;
    if (wakeSockets[1] >= 0) {
        const char byte = 1;
        // A full socket means a wake-up is already on its way.
        const ssize_t written = ::write(wakeSockets[1], &byte, 1);
        static_cast<void>(written);
    }
    errno = savedErrno;
}

void drain(int socket) {
    char buffer[16];
    while (::read(socket, buffer, sizeof buffer) > 0) {
    }
}

void installHandlers() {
    struct sigaction action {};
    action.sa_handler = handleSignal;
    sigemptyset(&action.sa_mask);
    // System calls that the signal interrupts continue, so code that does
    // not know about cancelling does not see failures it never expected.
    action.sa_flags = SA_RESTART;
    for (int index = 0; index < watchedSignalCount; ++index)
        ::sigaction(watchedSignals[index], &action, &previousActions[index]);
}

void restoreHandlers() {
    for (int index = 0; index < watchedSignalCount; ++index)
        ::sigaction(watchedSignals[index], &previousActions[index], nullptr);
}

void closeWakeSockets() {
    for (int &socket : wakeSockets) {
        if (socket >= 0)
            ::close(socket);
        socket = -1;
    }
}

} // namespace

CancelToken::CancelToken(QObject *parent) : QObject(parent) {}

bool CancelToken::isCancelled() const {
    return m_cancelled.load() || (m_signalFlag != nullptr && *m_signalFlag != 0);
}

void CancelToken::cancel() {
    // exchange() makes the first caller the only one that announces it.
    if (!m_cancelled.exchange(true))
        emit cancelled();
}

SignalCanceller::SignalCanceller(CancelToken *token, QObject *parent) : QObject(parent), m_token(token) {
    // The handler's state is static, so a second canceller would take the
    // first one's signals away. It stays inert instead.
    Q_ASSERT_X(activeCanceller == nullptr, "SignalCanceller", "only one may exist at a time");
    if (activeCanceller != nullptr || m_token == nullptr)
        return;
    activeCanceller = this;

    // The token may go first; then there is nothing left to cancel.
    connect(m_token, &QObject::destroyed, this, [this] { m_token = nullptr; });

    // A signal that an earlier canceller saw belongs to an earlier token.
    signalRaised = 0;
    m_token->m_signalFlag = &signalRaised;

    // Without the socket pair the flag alone still stops a run between its
    // steps; only the wake-up of a waiting event loop is lost.
    if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, wakeSockets) == 0) {
        m_notifier = new QSocketNotifier(wakeSockets[0], QSocketNotifier::Read, this);
        connect(m_notifier, &QSocketNotifier::activated, this, [this] {
            drain(wakeSockets[0]);
            if (m_token != nullptr)
                m_token->cancel();
        });
    } else {
        wakeSockets[0] = -1;
        wakeSockets[1] = -1;
    }
    installHandlers();
}

SignalCanceller::~SignalCanceller() {
    if (activeCanceller != this)
        return;
    // Handlers first: after this no handler can write to a closed socket, or
    // to whatever file gets the same number next.
    restoreHandlers();
    if (m_notifier != nullptr)
        m_notifier->setEnabled(false);
    closeWakeSockets();

    if (m_token != nullptr) {
        // The token outlives us and must stay cancelled without the flag,
        // which the next canceller resets.
        const bool raised = signalRaised != 0;
        m_token->m_signalFlag = nullptr;
        if (raised)
            m_token->cancel();
    }
    activeCanceller = nullptr;
}

} // namespace fixer
