#include "clock.h"

#include <QThread>

namespace fixer {

SystemClock::SystemClock() {
    m_timer.start();
}

qint64 SystemClock::elapsedMs() const {
    return m_timer.elapsed();
}

void SystemClock::sleepMs(int milliseconds) {
    if (milliseconds > 0)
        QThread::msleep(static_cast<unsigned long>(milliseconds));
}

QDateTime SystemClock::now() const {
    return QDateTime::currentDateTimeUtc();
}

} // namespace fixer
