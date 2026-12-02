#pragma once

#include <QDateTime>
#include <QString>
#include <QStringList>

#include "jsonc.h"
#include "result.h"

namespace fixer {

// Settings from ~/.config/fixer/config.json. The file is optional; a missing
// file or a missing key means the default. The JSON keys are the snake_case
// names in the comments. The file may carry comments and trailing commas, see
// jsonc.h.
struct Config {
    QString defaultModel = "models/gemini-3.6-flash"; // default_model
    int retentionDays = 30;                           // retention_days: 0, 7, 30 or 90; 0 keeps forever
    bool verifySelection = true;                      // verify_selection
    bool pasteInTerminals = false;                    // paste_in_terminals
    QStringList terminalClasses = defaultTerminalClasses(); // terminal_classes
    bool strictSelection = false;                     // strict_selection
    bool keepResultInClipboard = false;               // keep_result_in_clipboard
    int pasteSettleMs = 500;                          // paste_settle_ms, 0..5000
    int maxInputChars = 20000;                        // max_input_chars, 1..1000000
    int captureTimeoutMs = 400;                       // capture_timeout_ms, 50..5000
    QString copyKey = "auto";                         // copy_key: "auto" or "code:<number>"
    QString pasteKey = "auto";                        // paste_key: "auto" or "code:<number>"

    // ---- What load() found out about the file besides its values. Both stay
    // as they are here in a Config that code made by hand. ----

    // There was no config.json: everything above is a default.
    bool fileMissing = false;
    // A key of the file that Fixer does not know and that reads like
    // retention_days misspelt ("retention_day", "retentionDays",
    // "history_days"); empty when there is none. See retentionIsKnown().
    QString retentionLookalike;

    // Window classes treated as terminals where no `terminal` tag exists.
    static QStringList defaultTerminalClasses();

    // Reads and validates the file. A missing file gives the defaults. A file
    // that is not a JSON object, a value of the wrong type or out of range is
    // an error whose message names the key. Unknown keys are not errors; they
    // are appended to `unknownKeys` when it is given, for `fixer doctor`.
    static Result<Config> load(const QString &path, QStringList *unknownKeys = nullptr);

    // The sentence that says a key reads like retention_days misspelt and what
    // follows from it, for `fixer doctor`, `fixer config` and the window;
    // empty when there is no such key. The key is shown bounded, on one line.
    QString retentionWarning() const;

    // Every setting with what it means, its value here and its default, in
    // the order `fixer config` lists them and `fixer config init` writes them.
    QList<SettingInfo> describe() const;
};

// Whether history may be cleaned up by `config.retentionDays` right now.
// Deleting is the one thing a wrong setting cannot take back, so how long the
// user wants history kept has to be known beyond doubt:
//  - not while the file has a key that reads like retention_days misspelt.
//    Its owner meant to set the retention, and the default that applies
//    instead is not what they meant;
//  - when there was no file, only when there is still none and nothing in
//    its folder (or, without one, the nearest folder above) changed in the
//    last ten seconds. Several editors save a file by moving the old one out
//    of the way and writing a new one, and GNU stow takes a link away before
//    it puts it back; for a moment in between there is no config.json, and a
//    command that starts in that moment reads the defaults.
// When the answer is no, nothing is deleted this time; the next command asks
// again. A Config that code made by hand is taken at its word.
bool retentionIsKnown(const Config &config, const QString &configFile, const QDateTime &now);

// Fixed timings that are deliberately not settings.
namespace timing {
inline constexpr int keyHoldMs = 50;          // between a synthetic press and its release, as Omarchy's own Super+C
inline constexpr int clipboardPollMs = 15;    // between two looks at the clipboard
inline constexpr int clipboardWriteMs = 300;  // how long a write may take to become visible
inline constexpr int lateCopyGraceMs = 300;   // how long the clipboard is guarded after a window missed its time to answer Copy
inline constexpr int requestTimeoutMs = 30000;
inline constexpr int toolTimeoutMs = 2000;    // hyprctl, wl-copy, wl-paste
inline constexpr int keyringTimeoutMs = 15000; // secret-tool may wait for an unlock prompt
} // namespace timing

} // namespace fixer
