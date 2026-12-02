#include "log.h"

#include <QByteArray>

#include <cstdio>

#include "clock.h"

namespace fixer {

bool debugEnabled() {
    // Read once: a run asks before every step, and the answer cannot change
    // while it runs.
    static const bool enabled = [] {
        const QByteArray value = qgetenv("FIXER_DEBUG");
        return !value.isEmpty() && value != "0";
    }();
    return enabled;
}

void debugStep(const QString &step) {
    if (!debugEnabled())
        return;
    // The clock starts at the first step, so the numbers read as "time since
    // the run began" without main() having to hand a clock around.
    static SystemClock clock;
    const QByteArray line = "[fixer +" + QByteArray::number(clock.elapsedMs()).rightJustified(5, ' ') + "ms] "
        + step.toUtf8() + "\n";
    // One write per line, so two fixer processes on one terminal do not mix
    // their lines.
    fwrite(line.constData(), 1, static_cast<size_t>(line.size()), stderr);
    fflush(stderr);
}

} // namespace fixer
