#pragma once

#include <QString>

#include <optional>

namespace fixer {

// The small enumerations that several modules share, with the exact strings
// they are stored as. Where the Mac version of Fixer has the same field, the
// stored string is the Mac version's, so a history entry or an exported action
// reads the same on both.

enum class OutputMode {
    Replace, // the answer takes the place of the selection
    Append,  // the selection stays and the answer follows it
};
QString outputModeMacName(OutputMode mode);                       // "Replace", "Append": history and the Mac JSON
QString outputModeFileName(OutputMode mode);                      // "replace", "append": action files
std::optional<OutputMode> outputModeFromName(const QString &name); // accepts both spellings, any case

// Where the result ended up.
enum class DeliveryOutcome {
    PasteSent,   // the Paste key went to the window; whether the page took it is unknown
    Copied,      // the result is on the clipboard for the user to paste
    HistoryOnly, // even the clipboard could not be written; the result is in history
};
QString deliveryOutcomeName(DeliveryOutcome outcome);             // "pasteSent", "copied", "historyOnly"
std::optional<DeliveryOutcome> deliveryOutcomeFromName(const QString &name);

enum class EntryStatus { Running, Succeeded, Failed, Interrupted, Cancelled };
QString entryStatusName(EntryStatus status);                      // "running", "succeeded", "failed", "interrupted", "cancelled"
std::optional<EntryStatus> entryStatusFromName(const QString &name);

enum class EntryStage { Capture, Generation, Delivery };
QString entryStageName(EntryStage stage);                         // "capture", "generation", "delivery"
std::optional<EntryStage> entryStageFromName(const QString &name);

} // namespace fixer
