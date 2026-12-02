#include "messages.h"

#include <QStringList>

#include <optional>
#include <utility>

#include "textutil.h"

namespace fixer {

namespace {

// How long each kind of notice stays. A passing state disappears quickly; a
// result the user has to act on, or an error, stays long enough to be read.
constexpr int workingTimeoutMs = 40000;   // longer than the request may take
constexpr int pasteSentTimeoutMs = 1500;
constexpr int infoTimeoutMs = 6000;
constexpr int problemTimeoutMs = 10000;
constexpr int disclosureTimeoutMs = 15000;

// Limits for text that came from a tool or a server.
constexpr int maxDeliveryDetailChars = 120;
constexpr int maxReasonChars = 200;
constexpr int maxActionNameChars = 80;

// The headline is the action's name, which the user wrote in the action
// file: one bounded line, and never empty.
QString headlineFor(const QString &name) {
    const QString line = singleLine(name, maxActionNameChars);
    return line.isEmpty() ? QString("Fixer") : line;
}

Notice makeNotice(const QString &headline, const QString &body, Notice::Urgency urgency, int timeoutMs) {
    Notice notice;
    notice.headline = headlineFor(headline);
    notice.body = body;
    notice.urgency = urgency;
    notice.timeoutMs = timeoutMs;
    return notice;
}

// Sentences that carry a name, a number or a tool's answer. The catalogs hold
// each one with %1 where that value goes, so the words around it can be
// translated. The sentences themselves are written where the error is made
// (runner.cpp, actions.cpp, gemini.cpp, history.cpp, secrets.cpp,
// hyprland.cpp); a sentence that changes there without changing here is
// simply shown in English.
const QStringList &sentencePatterns() {
    static const QStringList patterns{
        "There is no action named \"%1\". Run fixer actions to see them.",
        "The action \"%1\" is switched off.",
        "The action \"%1\" uses {voice}, which this version does not support.",
        "The selection is longer than %1 characters.",
        "Hyprland did not accept the key: %1.",
        "Hyprland did not confirm the key: hyprctl gave no answer (exit code %1).",
        "Hyprland did not confirm the key: hyprctl said ok and exited with code %1.",
        "Hyprland did not confirm the key: hyprctl ended abnormally: %1.",
        "Hyprland did not confirm the key: %1.",
        "Could not reach Gemini: %1.",
        // The more specific pattern first: the first one that fits is used.
        "Gemini returned no text (blocked: %1).",
        "Gemini returned no text (%1).",
        "Invalid model id: \"%1\".",
        "The run lock could not be taken: %1.",
        "There is no history entry %1.",
        "Several history entries start with %1.",
        "The history entry %1 could not be read.",
        "Fixer cannot work in this Hyprland session. Not installed: %1.",
        "Fixer could not read the Gemini API key from the keyring: secret-tool exited with code %1.",
        "Fixer could not read the Gemini API key from the keyring: %1.",
        // Storing the key: what the window's key prompt can run into.
        "Fixer could not store the Gemini API key in the keyring: secret-tool exited with code %1.",
        "Fixer could not store the Gemini API key in the keyring: %1.",
    };
    return patterns;
}

// The value `sentence` carries where `pattern` has %1, or nothing when the
// sentence is not of that pattern.
std::optional<QString> valueIn(const QString &sentence, const QString &pattern) {
    const qsizetype at = pattern.indexOf("%1");
    if (at < 0)
        return std::nullopt;
    const QString before = pattern.left(at);
    const QString after = pattern.mid(at + 2);
    if (sentence.size() < before.size() + after.size() || !sentence.startsWith(before) || !sentence.endsWith(after))
        return std::nullopt;
    return sentence.mid(before.size(), sentence.size() - before.size() - after.size());
}

// The sentence in the user's language: as a whole when the catalog has it,
// else through its pattern, else as it is.
QString translated(const Localizer &localizer, const QString &sentence) {
    const QString whole = localizer.t(sentence);
    if (whole != sentence)
        return whole;
    for (const QString &pattern : sentencePatterns()) {
        const std::optional<QString> value = valueIn(sentence, pattern);
        if (!value)
            continue;
        // replace(), not arg(): the value is text from outside and may hold
        // a percent sign of its own.
        return localizer.t(pattern).replace("%1", *value);
    }
    return sentence;
}

} // namespace

Messages::Messages(Localizer localizer, bool withWindow, QString program)
    : m_localizer(std::move(localizer)), m_withWindow(withWindow), m_program(std::move(program)) {}

Notice Messages::working(const QString &actionName) const {
    Notice notice = makeNotice(actionName, m_localizer.t("Working…"), Notice::Urgency::Low, workingTimeoutMs);
    notice.actions << NoticeAction{m_localizer.t("Cancel"), {m_program, "cancel"}};
    return notice;
}

Notice Messages::pasteSent(const QString &actionName) const {
    return makeNotice(actionName, m_localizer.t("Paste sent"), Notice::Urgency::Low, pasteSentTimeoutMs);
}

Notice Messages::copied(const QString &actionName, DeliveryReason reason, const QString &detail) const {
    // After a paste nobody confirmed the text may already be in the window:
    // "paste with Super+V" alone would invite the user to insert it twice.
    const bool unconfirmed = reason == DeliveryReason::PasteUnconfirmed;
    QString body = unconfirmed
                       ? m_localizer.t("The paste was not confirmed — check the window, then paste with Super+V if "
                                       "the text is missing")
                       : m_localizer.t("Done — paste with Super+V");
    const QString why = unconfirmed ? QString() : describe(reason);
    if (!why.isEmpty())
        body += ". " + why;
    // The detail is a tool's answer (Hyprland, wl-copy): useful to a person
    // who reports a problem, but bounded and on one line.
    const QString cause = singleLine(detail, maxDeliveryDetailChars);
    if (!cause.isEmpty())
        body += " (" + cause + ')';
    Notice notice = unconfirmed ? makeNotice(actionName, body, Notice::Urgency::Normal, problemTimeoutMs)
                                : makeNotice(actionName, body, Notice::Urgency::Low, infoTimeoutMs);
    // The result was not pasted, so the place that shows it is one press away.
    if (m_withWindow)
        notice.actions << NoticeAction{m_localizer.t("Open"), {m_program, "open"}};
    return notice;
}

Notice Messages::noSelection(const QString &actionName) const {
    return makeNotice(actionName, m_localizer.t("No text selected"), Notice::Urgency::Low, infoTimeoutMs);
}

Notice Messages::busy(const QString &runningActionName) const {
    // The running action's name is read back from the run file, so it is
    // reduced to one bounded line like any text Fixer did not just produce.
    const QString body = m_localizer.t("Busy: %1").arg(singleLine(runningActionName, maxActionNameChars));
    return makeNotice("Fixer", body, Notice::Urgency::Low, infoTimeoutMs);
}

Notice Messages::cancelled(const QString &actionName) const {
    return makeNotice(actionName, m_localizer.t("Cancelled"), Notice::Urgency::Low, infoTimeoutMs);
}

Notice Messages::incomplete(const QString &actionName) const {
    Notice notice = makeNotice(actionName, m_localizer.t("The answer is incomplete — it is in history"),
                               Notice::Urgency::Normal, problemTimeoutMs);
    if (m_withWindow)
        notice.actions << NoticeAction{m_localizer.t("Open"), {m_program, "open"}};
    return notice;
}

Notice Messages::failed(const QString &actionName, const Error &error, const QString &historyId) const {
    Notice notice = makeNotice(actionName, describe(error), Notice::Urgency::Normal, problemTimeoutMs);
    if (!historyId.isEmpty())
        notice.actions << NoticeAction{m_localizer.t("Retry"), {m_program, "retry", historyId}};
    if (m_withWindow)
        notice.actions << NoticeAction{m_localizer.t("Open"), {m_program, "open"}};
    return notice;
}

Notice Messages::disclosure() const {
    Notice notice =
        makeNotice("Fixer", m_localizer.t("Fixer sends the selected text to Google Gemini with your own API key."),
                   Notice::Urgency::Normal, disclosureTimeoutMs);
    // Kept in the notification history: it is the one note the user may want
    // to read again.
    notice.transient = false;
    return notice;
}

QString Messages::describe(const Error &error) const {
    QString text = translated(m_localizer, error.message);
    // Hyprland's answer is the only clue to why a key was refused. A message
    // that already quotes it ("Hyprland did not accept the key: <answer>.")
    // does not need it twice.
    if (error.code == ErrorCode::KeyRejected && !error.detail.isEmpty() && !error.message.contains(error.detail))
        text += ' ' + error.detail;
    return singleLine(text, maxReasonChars);
}

QString Messages::describe(DeliveryReason reason) const {
    switch (reason) {
    case DeliveryReason::None:
    case DeliveryReason::Cancelled:
        return {};
    case DeliveryReason::CopyOnly: return m_localizer.t("A retry only fills the clipboard.");
    case DeliveryReason::WindowChanged: return m_localizer.t("The window changed.");
    case DeliveryReason::Terminal: return m_localizer.t("Fixer does not paste into terminals.");
    case DeliveryReason::SelectionChanged: return m_localizer.t("Other text is selected now.");
    case DeliveryReason::SelectionGone: return m_localizer.t("Nothing is selected any more.");
    case DeliveryReason::KeyRejected: return m_localizer.t("Hyprland did not accept the key.");
    case DeliveryReason::KeyUnconfirmed: return m_localizer.t("Hyprland did not confirm the key.");
    case DeliveryReason::PasteUnconfirmed: return m_localizer.t("Hyprland did not confirm the paste.");
    case DeliveryReason::ClipboardError: return m_localizer.t("The clipboard could not be used.");
    }
    return {};
}

} // namespace fixer
