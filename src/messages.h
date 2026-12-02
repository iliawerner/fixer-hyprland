#pragma once

#include <QString>

#include "delivery.h"
#include "localizer.h"
#include "notify.h"
#include "result.h"

namespace fixer {

// Every notification a run can show, in one place, so the wording, the
// buttons and the translations are decided together. The English texts here
// are the keys of the catalogs in src/i18n/.
//
//   moment                    headline        body                                             buttons
//   request sent              <action name>   Working…                                         Cancel
//   paste sent                <action name>   Paste sent                                       –        (1.5 s)
//   result on the clipboard   <action name>   Done — paste with Super+V  (+ why, + detail)     Open
//   paste not confirmed       <action name>   The paste was not confirmed — check the window,  Open
//                                             then paste with Super+V if the text is missing
//   nothing selected          <action name>   No text selected                                 –
//   busy                      Fixer           Busy: <running action>                           –
//   cancelled                 <action name>   Cancelled                                        –
//   incomplete answer         <action name>   The answer is incomplete — it is in history      Open
//   error                     <action name>   <short reason>                                   Retry (when a history entry exists), Open
//   first request ever        Fixer           Fixer sends the selected text to Google Gemini   –        (15 s, kept)
//                                             with your own API key.
//
// The buttons run `fixer cancel`, `fixer retry <id>` and `fixer open`. "Open"
// is there only when this copy of Fixer has its window (`withWindow`); it
// joins every notice after which the result is somewhere other than in the
// window the user was typing in. Errors and the unconfirmed paste are
// Normal urgency, everything else Low. No text of the user's and no model output ever appears in a
// notice. The headline is one line of at most 80 characters and never empty:
// an action without a usable name is shown as "Fixer".
class Messages {
public:
    explicit Messages(Localizer localizer, bool withWindow = false, QString program = "fixer");

    Notice working(const QString &actionName) const;
    Notice pasteSent(const QString &actionName) const;
    // `detail` is the technical cause for KeyRejected and ClipboardError; it
    // is appended through singleLine().
    Notice copied(const QString &actionName, DeliveryReason reason, const QString &detail = {}) const;
    Notice noSelection(const QString &actionName) const;
    Notice busy(const QString &runningActionName) const;
    Notice cancelled(const QString &actionName) const;
    Notice incomplete(const QString &actionName) const;
    // `historyId` is empty when there is nothing to retry: no Retry button then.
    Notice failed(const QString &actionName, const Error &error, const QString &historyId) const;
    // The one-time note that the selected text is sent to Google Gemini with
    // the user's own key. Normal urgency, 15 seconds, not transient, no buttons.
    Notice disclosure() const;

    // A short reason for an error, translated where a translation exists: the
    // error's message, with the detail appended where it is the useful part
    // (KeyRejected) unless the message already contains it. At most 200
    // characters, one line. A sentence that carries a value (an action's
    // name, a number, a tool's answer) is translated through its pattern: the
    // catalogs hold it with %1 where the value goes, and the value is shown
    // as it is.
    QString describe(const Error &error) const;
    // Why the result was left on the clipboard, or empty for DeliveryReason::None.
    QString describe(DeliveryReason reason) const;

    const Localizer &localizer() const { return m_localizer; }

private:
    Localizer m_localizer;
    bool m_withWindow;
    QString m_program;
};

} // namespace fixer
