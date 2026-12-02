#pragma once

#include <QList>
#include <QPair>
#include <QString>

#include <optional>

#include "result.h"
#include "types.h"

namespace fixer {

// An action: a prompt and how its answer is used. On disk it is a text file
// in ~/.config/fixer/actions/, named <name>.txt, where <name> is also the
// argument of `fixer run`:
//
//   ---
//   name: Fix grammar
//   model: models/gemini-3.6-flash
//   output: replace
//   enabled: true
//   ---
//   Fix grammar and make it sound simple and natural: {text}. Return only the corrected text.
//
// The header is optional; a file without one is all prompt.
struct Action {
    QString file;     // the file name without ".txt"
    QString name;     // header `name`; the file name when the header has none
    QString model;    // header `model`; empty means the default model from the settings
    OutputMode output = OutputMode::Replace;
    bool enabled = true;
    QString id;       // header `id`: a UUID carried over from the Mac version; may be empty
    QString prompt;   // the body
    // Header keys Fixer does not know, in file order. They are kept when the
    // file is written again and otherwise ignored.
    QList<QPair<QString, QString>> extraHeader;

    bool usesSelection() const;   // the prompt contains {text}
    bool usesVoice() const;       // the prompt contains {voice}, which this version cannot run
    // A run reads the selection when the prompt needs it or the output keeps it.
    bool needsCapture() const { return usesSelection() || output == OutputMode::Append; }
};

struct ActionProblem {
    QString file;     // the file name with ".txt"
    int line = 0;     // 1-based; 0 when the problem is not about one line
    QString message;  // an English sentence
};

// Parses the text of an action file.
//
// - A UTF-8 byte order mark and Windows line ends are accepted.
// - A header exists only when the first line is exactly "---". It ends at the
//   next line that is exactly "---"; a header that never ends is an error.
// - Header lines are "key: value", split at the first colon, both sides
//   trimmed. Empty lines are skipped. A line without a colon is an error.
//   Known keys: name, model, output (replace | append), enabled (true |
//   false), id. A bad value for a known key is an error naming the line.
//   A known key given twice is an error. Unknown keys go to extraHeader.
// - The body is everything after the header with leading and trailing blank
//   lines removed; inner lines stay as they are. An empty body is an error.
// - `model`, when given, must pass isValidModelId().
//
// On failure the Result holds an ActionInvalid error whose message reads like
// "fix-grammar.txt, line 3: output must be replace or append." and, when
// `problem` is given, the same split into file, line and message.
Result<Action> parseAction(const QString &fileName, const QString &text, ActionProblem *problem = nullptr);

// The file text for an action: a header with name, model (when set), output,
// enabled, id (when set) and the extra keys, then the prompt and a newline.
QString serializeAction(const Action &action);

// The prompt sent to the model: every "{text}" in the action's prompt replaced
// with the selection. Without "{text}" the prompt is sent as it is; unlike the
// Mac version, the selection is NOT appended to it.
QString buildPrompt(const Action &action, const QString &selection);

// What is delivered. Replace: the answer. Append: the source, a line break and
// the answer; just the answer when there is no source. The exact separator and
// trimming follow the Mac version (see docs/ARCHITECTURE.md, "Text rules").
QString composeOutput(OutputMode mode, const std::optional<QString> &source, const QString &answer);

// The folder of action files.
class ActionStore {
public:
    explicit ActionStore(QString directory);

    QString directory() const { return m_directory; }
    QString pathFor(const QString &name) const;   // <directory>/<name>.txt

    // The action named `name`. ActionNotFound when there is no such file (or
    // the name is not a valid action name), ActionInvalid when it does not
    // parse. A disabled action or one that uses {voice} loads fine: whether it
    // may run is the runner's decision.
    Result<Action> load(const QString &name) const;

    struct Listing {
        QList<Action> actions;          // the files that parse, sorted by file name
        QList<ActionProblem> problems;  // one per file that does not, and per file with an unusable name
    };
    Listing list() const;

    // Writes <name>.txt atomically, creating the folder. With `overwrite`
    // false an existing file is an error and is left alone.
    VoidResult save(const Action &action, bool overwrite) const;

    // First run: when the folder does not exist or holds no file at all,
    // creates it with the one starter action "fix-grammar". Returns true when
    // it created the action. The commands that call it are listed in cli.h.
    Result<bool> ensureFirstRun() const;

private:
    QString m_directory;
};

} // namespace fixer
