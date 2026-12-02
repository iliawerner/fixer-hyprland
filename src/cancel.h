#pragma once

#include <QObject>

#include <atomic>
#include <csignal>

class QSocketNotifier;

namespace fixer {

// Tells a run that it should stop. Steps that block (a process, a sleep) look
// at isCancelled() between themselves; the network wait also listens to
// cancelled(), which arrives through the event loop.
class CancelToken : public QObject {
    Q_OBJECT

public:
    explicit CancelToken(QObject *parent = nullptr);

    // True once cancel() ran or a watched signal arrived. Safe to call at any time.
    bool isCancelled() const;

public slots:
    void cancel();

signals:
    void cancelled();

private:
    friend class SignalCanceller;
    std::atomic<bool> m_cancelled{false};
    // Set by SignalCanceller: the flag its signal handler raises, so a signal
    // is seen even while no event loop is running.
    const volatile std::sig_atomic_t *m_signalFlag = nullptr;
};

// Turns SIGINT, SIGTERM and SIGHUP into a cancelled token, the way Omasnap
// stops its running instance: the handler only raises a flag and writes one
// byte to a socket pair, and a QSocketNotifier calls token->cancel() from the
// event loop. One per process. The destructor restores the previous handlers.
class SignalCanceller : public QObject {
    Q_OBJECT

public:
    explicit SignalCanceller(CancelToken *token, QObject *parent = nullptr);
    ~SignalCanceller() override;

private:
    CancelToken *m_token;
    QSocketNotifier *m_notifier = nullptr;
};

} // namespace fixer
