#pragma once

#include <QByteArray>
#include <QList>
#include <QStringList>

#include "actions.h"

namespace fixer {

// What an import did, as lists of action names for the report.
struct ImportReport {
    QStringList created;          // new files written, as "Name (file-name)"
    QStringList updated;          // files replaced because of --update
    QStringList unchanged;        // an action with the same id already exists and --update was not given
    QStringList skippedDictation; // the Mac version's built-in Dictation action
    QStringList disabledVoice;    // imported switched off because the prompt uses {voice}
    QStringList withoutText;      // imported as they are, but they behave differently here: no {text}
    QStringList problems;         // entries that could not be read, each as a sentence
};

// Imports the actions the Mac version stores in its settings under
// `savedActions` (a JSON array; the guide shows the command that extracts it).
//
// - Every text action becomes a file: id, name, prompt, model, output mode and
//   the enabled flag carry over. Shortcuts do not.
// - The file name is slugify(name); when that is empty, "action-" and the
//   first eight characters of the id. A name that is taken by another action
//   gets "-2", "-3", ….
// - The built-in Dictation action is skipped.
// - An action whose prompt uses {voice} is imported with enabled false.
// - An action without {text} is imported unchanged and listed in withoutText.
// - An existing action with the same id is left alone, or replaced in the same
//   file when `update` is true.
//
// The whole array is validated first; a file that is not a JSON array is an
// error and nothing is written. Entries that cannot be read are reported in
// `problems` and do not stop the others.
Result<ImportReport> importMacActions(const QByteArray &json, const ActionStore &store, bool update);

// The same JSON the Mac version stores, with its field names, for the day it
// learns to import: one object per action, text actions only.
QByteArray exportMacActions(const QList<Action> &actions);

} // namespace fixer
