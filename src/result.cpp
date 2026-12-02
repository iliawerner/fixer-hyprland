#include "result.h"

namespace fixer {

QString errorCodeName(ErrorCode code) {
    // No default label, so the compiler points at this switch when a code is added.
    switch (code) {
    case ErrorCode::Internal: return "internal";
    case ErrorCode::Usage: return "usage";
    case ErrorCode::Unsupported: return "unsupported";
    case ErrorCode::MissingTool: return "missingTool";
    case ErrorCode::Busy: return "busy";
    case ErrorCode::ActionNotFound: return "actionNotFound";
    case ErrorCode::ActionDisabled: return "actionDisabled";
    case ErrorCode::ActionInvalid: return "actionInvalid";
    case ErrorCode::VoiceUnsupported: return "voiceUnsupported";
    case ErrorCode::NoKey: return "noKey";
    case ErrorCode::Keyring: return "keyring";
    case ErrorCode::InvalidModel: return "invalidModel";
    case ErrorCode::NoActiveWindow: return "noActiveWindow";
    case ErrorCode::NoSelection: return "noSelection";
    case ErrorCode::InputTooLong: return "inputTooLong";
    case ErrorCode::StrictMismatch: return "strictMismatch";
    case ErrorCode::WindowChanged: return "windowChanged";
    case ErrorCode::KeyRejected: return "keyRejected";
    case ErrorCode::Clipboard: return "clipboard";
    case ErrorCode::HistoryWrite: return "historyWrite";
    case ErrorCode::HistoryRead: return "historyRead";
    case ErrorCode::Network: return "network";
    case ErrorCode::Timeout: return "timeout";
    case ErrorCode::Http: return "http";
    case ErrorCode::EmptyAnswer: return "emptyAnswer";
    case ErrorCode::Incomplete: return "incomplete";
    case ErrorCode::Cancelled: return "cancelled";
    }
    // Only a value that is not an enumerator gets here.
    return "internal";
}

} // namespace fixer
