#pragma once

#include <QString>

namespace fixer {

// Step timings on stderr when FIXER_DEBUG is set, for measuring a run:
//   [fixer +  87ms] capture: copied 23 chars
// A step is a fixed word plus numbers. Never pass the selection, the prompt,
// the answer, a window title or the key: a hotkey's stderr ends in the
// compositor's log.
bool debugEnabled();
void debugStep(const QString &step);

} // namespace fixer
