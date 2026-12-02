#pragma once

#include <QDateTime>
#include <QElapsedTimer>

namespace fixer {

// Time, as the run sees it. Everything that waits goes through this, so the
// tests replace it with a clock that jumps instead of sleeping and that can
// change the fake desktop "while" a wait is in progress.
class Clock {
public:
    virtual ~Clock() = default;

    virtual qint64 elapsedMs() const = 0;   // monotonic, from an arbitrary start
    virtual void sleepMs(int milliseconds) = 0;
    virtual QDateTime now() const = 0;      // wall clock, UTC
};

class SystemClock final : public Clock {
public:
    SystemClock();

    qint64 elapsedMs() const override;
    void sleepMs(int milliseconds) override;
    QDateTime now() const override;

private:
    QElapsedTimer m_timer;
};

} // namespace fixer
