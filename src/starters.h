#pragma once

#include <QList>

#include "actions.h"

namespace fixer {

// The ten starter actions of the Mac version, with the same names, prompts
// and output modes. The first one is "fix-grammar", the action a fresh
// install starts with; `fixer actions starter` adds the rest. `file` is the
// slug of the name; `model` is empty so each follows the default model.
QList<Action> starterActions();

// The action a first run creates: starterActions().first().
Action firstStarterAction();

} // namespace fixer
