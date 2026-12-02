#pragma once

#include <QString>

#include <optional>
#include <utility>

namespace fixer {

// Why an operation did not produce its value. The names are stable: tests and
// `fixer run --json` print them through errorCodeName().
enum class ErrorCode {
    Internal,
    Usage,            // a bad command line
    Unsupported,      // not a session Fixer can work in (not Hyprland)
    MissingTool,      // the session is fine, but a program Fixer needs is not installed
    Busy,             // another run holds the lock
    ActionNotFound,
    ActionDisabled,
    ActionInvalid,    // the action file has an error; the message names file and line
    VoiceUnsupported, // the prompt uses {voice}
    NoKey,            // no Gemini key in the keyring or the environment
    Keyring,          // the keyring is locked, missing, or did not answer
    InvalidModel,
    NoActiveWindow,
    NoSelection,
    InputTooLong,
    StrictMismatch,   // strict_selection: the copy differs from PRIMARY
    WindowChanged,
    KeyRejected,      // Hyprland did not accept the key; detail carries its answer
    Clipboard,        // wl-copy or wl-paste failed
    HistoryWrite,
    HistoryRead,
    Network,
    Timeout,
    Http,             // a non-200 answer; detail carries the status code
    EmptyAnswer,      // 200 without text: a blocked prompt or no candidates
    Incomplete,       // 200 with text and a finishReason other than STOP
    Cancelled,
};

// camelCase, as the JSON output spells it: "noSelection", "windowChanged".
QString errorCodeName(ErrorCode code);

// `message` is one English sentence that is safe to print, store in history
// and show in a notification: it never holds the user's text, the prompt, the
// model's answer or the API key. `detail` is technical context (a tool's
// stderr, an HTTP status); it is bounded and may be empty.
struct Error {
    ErrorCode code = ErrorCode::Internal;
    QString message;
    QString detail;
};

// A value or the reason there is none. Check ok() before value().
template <typename T>
class Result {
public:
    Result(T value) : m_value(std::move(value)) {}
    Result(Error error) : m_error(std::move(error)) {}

    bool ok() const { return m_value.has_value(); }
    explicit operator bool() const { return ok(); }

    const T &value() const { return *m_value; }
    T &value() { return *m_value; }
    T take() { return std::move(*m_value); }
    const Error &error() const { return *m_error; }

private:
    std::optional<T> m_value;
    std::optional<Error> m_error;
};

// For operations that only succeed or fail: `return success();` or `return Error{…};`.
struct Unit {};
using VoidResult = Result<Unit>;
inline VoidResult success() { return Unit{}; }

} // namespace fixer
