#pragma once

#include <QObject>
#include <QPointer>
#include <QThreadPool>

#include <functional>
#include <memory>
#include <utility>

namespace fixer {

// Runs work that blocks (a folder full of files, the keyring, a request) away
// from the window's thread and brings the result back to it, so the window
// never stops answering.
//
// The rules that keep this safe: `work` runs on another thread and touches
// only what it was given by value; `done` runs on the thread of this object,
// and only while `owner` still exists. The destructor waits for work that is
// still running, so nothing ever reports to an object that is gone.
//
// There are two kinds of work, each with threads of its own. run() is for
// what is over in a moment: reading files, the clipboard, starting a program.
// runSlow() is for what may wait a long time for something outside: a keyring
// that asks to be unlocked (secret-tool waits 15 seconds), a request to
// Gemini (30). Kept apart, a locked keyring never holds back the list of
// operations or a copy.
//
// In a test `inlineWork` runs everything at once on the calling thread, which
// makes every step of the window synchronous and its tests plain.
class Background : public QObject {
    Q_OBJECT

public:
    explicit Background(bool inlineWork = false, QObject *parent = nullptr) : QObject(parent), m_inline(inlineWork) {
        m_quick.setMaxThreadCount(2);
        m_slow.setMaxThreadCount(2);
    }
    ~Background() override { waitForIdle(); }

    template <typename T>
    void run(QObject *owner, std::function<T()> work, std::function<void(T)> done) {
        start(m_quick, owner, std::move(work), std::move(done));
    }

    template <typename T>
    void runSlow(QObject *owner, std::function<T()> work, std::function<void(T)> done) {
        start(m_slow, owner, std::move(work), std::move(done));
    }

    // Waits until nothing is running. For tests of the real, threaded path.
    void waitForIdle() {
        m_quick.waitForDone();
        m_slow.waitForDone();
    }

private:
    template <typename T>
    void start(QThreadPool &pool, QObject *owner, std::function<T()> work, std::function<void(T)> done) {
        if (m_inline) {
            done(work());
            return;
        }
        QPointer<QObject> alive(owner);
        pool.start([this, alive, work = std::move(work), done = std::move(done)]() mutable {
            auto result = std::make_shared<T>(work());
            QMetaObject::invokeMethod(
                this,
                [alive, result, done = std::move(done)] {
                    if (alive)
                        done(std::move(*result));
                },
                Qt::QueuedConnection);
        });
    }

    bool m_inline;
    QThreadPool m_quick;
    QThreadPool m_slow;
};

} // namespace fixer
