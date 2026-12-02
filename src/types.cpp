#include "types.h"

namespace fixer {

QString outputModeMacName(OutputMode mode) {
    switch (mode) {
    case OutputMode::Replace: return "Replace";
    case OutputMode::Append: return "Append";
    }
    return "Replace";
}

QString outputModeFileName(OutputMode mode) {
    switch (mode) {
    case OutputMode::Replace: return "replace";
    case OutputMode::Append: return "append";
    }
    return "replace";
}

std::optional<OutputMode> outputModeFromName(const QString &name) {
    // One reader for both spellings: the Mac JSON says "Replace", an action
    // file says "replace", and a person typing the file may write either.
    if (name.compare("replace", Qt::CaseInsensitive) == 0)
        return OutputMode::Replace;
    if (name.compare("append", Qt::CaseInsensitive) == 0)
        return OutputMode::Append;
    return std::nullopt;
}

QString deliveryOutcomeName(DeliveryOutcome outcome) {
    switch (outcome) {
    case DeliveryOutcome::PasteSent: return "pasteSent";
    case DeliveryOutcome::Copied: return "copied";
    case DeliveryOutcome::HistoryOnly: return "historyOnly";
    }
    return "historyOnly";
}

std::optional<DeliveryOutcome> deliveryOutcomeFromName(const QString &name) {
    if (name == "pasteSent")
        return DeliveryOutcome::PasteSent;
    if (name == "copied")
        return DeliveryOutcome::Copied;
    if (name == "historyOnly")
        return DeliveryOutcome::HistoryOnly;
    return std::nullopt;
}

QString entryStatusName(EntryStatus status) {
    switch (status) {
    case EntryStatus::Running: return "running";
    case EntryStatus::Succeeded: return "succeeded";
    case EntryStatus::Failed: return "failed";
    case EntryStatus::Interrupted: return "interrupted";
    case EntryStatus::Cancelled: return "cancelled";
    }
    return "failed";
}

std::optional<EntryStatus> entryStatusFromName(const QString &name) {
    if (name == "running")
        return EntryStatus::Running;
    if (name == "succeeded")
        return EntryStatus::Succeeded;
    if (name == "failed")
        return EntryStatus::Failed;
    if (name == "interrupted")
        return EntryStatus::Interrupted;
    if (name == "cancelled")
        return EntryStatus::Cancelled;
    return std::nullopt;
}

QString entryStageName(EntryStage stage) {
    switch (stage) {
    case EntryStage::Capture: return "capture";
    case EntryStage::Generation: return "generation";
    case EntryStage::Delivery: return "delivery";
    }
    return "capture";
}

std::optional<EntryStage> entryStageFromName(const QString &name) {
    if (name == "capture")
        return EntryStage::Capture;
    if (name == "generation")
        return EntryStage::Generation;
    if (name == "delivery")
        return EntryStage::Delivery;
    return std::nullopt;
}

} // namespace fixer
