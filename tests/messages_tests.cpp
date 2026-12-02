// The notification texts and the localizer: every notice's fields, the
// translation catalogs, and how the language of a session is found.

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSet>
#include <QTemporaryDir>
#include <QtTest>

#include "fakes.h"
#include "localizer.h"
#include "messages.h"
#include "textutil.h"

Q_DECLARE_METATYPE(fixer::DeliveryReason)

using namespace fixer;
using namespace fixer::test;

namespace {

// Every text a notice can show, and the fixed error messages other modules
// produce verbatim. Each one must be in both catalogs.
const QStringList englishTexts{
    "Working…",
    "Paste sent",
    "Done — paste with Super+V",
    "No text selected",
    "Busy: %1",
    "Cancelled",
    "The answer is incomplete — it is in history",
    "Fixer sends the selected text to Google Gemini with your own API key.",
    "Cancel",
    "Retry",
    "The window changed.",
    "Fixer does not paste into terminals.",
    "Other text is selected now.",
    "Nothing is selected any more.",
    "Hyprland did not accept the key.",
    "The clipboard could not be used.",
    "A retry only fills the clipboard.",
    "No Gemini API key is set. Run fixer key set.",
    "Gemini did not answer in 30 seconds.",
    "The Gemini response could not be read.",
    "Gemini returned an incomplete response. The partial result is in history.",
    "There is no active window.",
    "The clipboard could not be written.",
    "The history entry could not be written.",
    "The result could not be saved to history. It is on the clipboard.",
    "The result could not be saved to history or put on the clipboard.",
    "The clipboard could not be written. The result is in history.",
    "The window changed before the selection could be read.",
    "The copied text does not match the selection.",
    "There is nothing in history to repeat.",
    "That operation has no text to repeat.",
    "Hyprland did not report the active window.",
    "The paste was not confirmed — check the window, then paste with Super+V if the text is missing",
    "Hyprland did not confirm the paste.",
    "Hyprland did not confirm the key.",
    "Hyprland did not confirm the key: hyprctl did not answer.",
    "Hyprland did not confirm the key: hyprctl ended abnormally.",
    "Hyprland did not accept the key: hyprctl could not be run.",
    "Hyprland did not accept the key: invalid window address.",
    "Hyprland did not accept the key: invalid key setting.",
    "Gemini returned no text (no text returned).",
    "Could not reach Gemini: unknown network error.",
    "Fixer could not read the Gemini API key from the keyring: secret-tool is not installed.",
    "Fixer could not read the Gemini API key from the keyring: the keyring did not answer.",
};

// The error sentences that carry a value, as the modules that make them write
// them, with the value each one carries. The catalogs hold every one with %1
// in the value's place.
struct Carried {
    QString sentence;
    QString pattern;
    QString value;
};
const QList<Carried> carriedSentences{
    {"There is no action named \"summarise\". Run fixer actions to see them.",
     "There is no action named \"%1\". Run fixer actions to see them.", "summarise"},
    {"The action \"off\" is switched off.", "The action \"%1\" is switched off.", "off"},
    {"The action \"dictate\" uses {voice}, which this version does not support.",
     "The action \"%1\" uses {voice}, which this version does not support.", "dictate"},
    {"The selection is longer than 20000 characters.", "The selection is longer than %1 characters.", "20000"},
    {"Hyprland did not accept the key: error: key not found.", "Hyprland did not accept the key: %1.",
     "error: key not found"},
    {"Hyprland did not confirm the key: hyprctl gave no answer (exit code 7).",
     "Hyprland did not confirm the key: hyprctl gave no answer (exit code %1).", "7"},
    {"Hyprland did not confirm the key: hyprctl said ok and exited with code 3.",
     "Hyprland did not confirm the key: hyprctl said ok and exited with code %1.", "3"},
    {"Hyprland did not confirm the key: hyprctl ended abnormally: terminate called.",
     "Hyprland did not confirm the key: hyprctl ended abnormally: %1.", "terminate called"},
    {"Hyprland did not confirm the key: something nobody foresaw.", "Hyprland did not confirm the key: %1.",
     "something nobody foresaw"},
    {"Could not reach Gemini: Host generativelanguage.googleapis.com not found.", "Could not reach Gemini: %1.",
     "Host generativelanguage.googleapis.com not found"},
    {"Gemini returned no text (blocked: SAFETY).", "Gemini returned no text (blocked: %1).", "SAFETY"},
    {"Gemini returned no text (RECITATION).", "Gemini returned no text (%1).", "RECITATION"},
    {"Fixer could not read the Gemini API key from the keyring: secret-tool exited with code 3.",
     "Fixer could not read the Gemini API key from the keyring: secret-tool exited with code %1.", "3"},
    {"Fixer could not read the Gemini API key from the keyring: Cannot autolaunch D-Bus without X11 $DISPLAY.",
     "Fixer could not read the Gemini API key from the keyring: %1.", "Cannot autolaunch D-Bus without X11 $DISPLAY"},
    // What the window's key prompt can run into; the more specific pattern wins here too.
    {"Fixer could not store the Gemini API key in the keyring: secret-tool exited with code 3.",
     "Fixer could not store the Gemini API key in the keyring: secret-tool exited with code %1.", "3"},
    {"Fixer could not store the Gemini API key in the keyring: Cannot create an item in a locked collection.",
     "Fixer could not store the Gemini API key in the keyring: %1.", "Cannot create an item in a locked collection"},
    {"Invalid model id: \"models/../x\".", "Invalid model id: \"%1\".", "models/../x"},
    {"The run lock could not be taken: the lock file /run/x could not be used.",
     "The run lock could not be taken: %1.", "the lock file /run/x could not be used"},
    {"There is no history entry 3f6c2c1e.", "There is no history entry %1.", "3f6c2c1e"},
    {"Several history entries start with 3f.", "Several history entries start with %1.", "3f"},
    {"The history entry 3f6c2c1e could not be read.", "The history entry %1 could not be read.", "3f6c2c1e"},
    {"Fixer cannot work in this Hyprland session. Not installed: wl-copy, wl-paste.",
     "Fixer cannot work in this Hyprland session. Not installed: %1.", "wl-copy, wl-paste"},
};

const QString marker = "SECRETMARKER";

QJsonObject readCatalog(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return QJsonDocument::fromJson(file.readAll()).object();
}

// The keys of a catalog in the order the file lists them; a parsed
// QJsonObject would sort them and hide the file's own order.
QStringList keysInFileOrder(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    static const QRegularExpression keyPattern("^\\s*\"((?:[^\"\\\\]|\\\\.)*)\"\\s*:");
    QStringList keys;
    for (const QByteArray &line : file.readAll().split('\n')) {
        const QRegularExpressionMatch match = keyPattern.match(QString::fromUtf8(line));
        if (match.hasMatch())
            keys << match.captured(1);
    }
    return keys;
}

QSet<QString> placeholders(const QString &text) {
    static const QRegularExpression pattern("%[0-9]+");
    QSet<QString> found;
    for (auto match = pattern.globalMatch(text); match.hasNext();)
        found.insert(match.next().captured());
    return found;
}

void writeFile(const QString &path, const QByteArray &content) {
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(content);
}

Messages english(bool withWindow = false) { return Messages(Localizer("en"), withWindow, "/usr/bin/fixer"); }
Messages russian() { return Messages(Localizer("ru"), false, "fixer"); }

// Every line a notice shows, its buttons included.
QString allText(const Notice &notice) {
    QString text = notice.headline + "\n" + notice.body + "\n";
    for (const NoticeAction &action : notice.actions)
        text += action.label + "\n" + action.command.join(' ') + "\n";
    return text;
}

} // namespace

class MessagesTests : public QObject {
    Q_OBJECT

private slots:
    // ---- Notices ----

    void workingIsLowTransientWithACancelButton() {
        const Notice notice = english().working("Fix grammar");
        QCOMPARE(notice.headline, QString("Fix grammar"));
        QCOMPARE(notice.body, QString("Working…"));
        QCOMPARE(notice.urgency, Notice::Urgency::Low);
        QCOMPARE(notice.timeoutMs, 40000);
        QVERIFY(notice.transient);
        QCOMPARE(notice.actions.size(), 1);
        QCOMPARE(notice.actions[0].label, QString("Cancel"));
        QCOMPARE(notice.actions[0].command, (QStringList{"/usr/bin/fixer", "cancel"}));
    }

    void pasteSentShowsForASecondAndAHalf() {
        const Notice notice = english().pasteSent("Fix grammar");
        QCOMPARE(notice.headline, QString("Fix grammar"));
        QCOMPARE(notice.body, QString("Paste sent"));
        QCOMPARE(notice.urgency, Notice::Urgency::Low);
        QCOMPARE(notice.timeoutMs, 1500);
        QVERIFY(notice.transient);
        QVERIFY(notice.actions.isEmpty());
    }

    void copiedWithoutAReasonIsTheBareText() {
        const Notice notice = english().copied("Fix grammar", DeliveryReason::None);
        QCOMPARE(notice.headline, QString("Fix grammar"));
        QCOMPARE(notice.body, QString("Done — paste with Super+V"));
        QCOMPARE(notice.urgency, Notice::Urgency::Low);
        QCOMPARE(notice.timeoutMs, 6000);
        QVERIFY(notice.transient);
        QVERIFY(notice.actions.isEmpty());
        QCOMPARE(english().copied("Fix grammar", DeliveryReason::Cancelled).body,
                 QString("Done — paste with Super+V"));
    }

    void copiedAppendsEachReason_data() {
        QTest::addColumn<DeliveryReason>("reason");
        QTest::addColumn<QString>("why");
        QTest::newRow("window") << DeliveryReason::WindowChanged << "The window changed.";
        QTest::newRow("terminal") << DeliveryReason::Terminal << "Fixer does not paste into terminals.";
        QTest::newRow("selection changed") << DeliveryReason::SelectionChanged << "Other text is selected now.";
        QTest::newRow("selection gone") << DeliveryReason::SelectionGone << "Nothing is selected any more.";
        QTest::newRow("key rejected") << DeliveryReason::KeyRejected << "Hyprland did not accept the key.";
        QTest::newRow("key unconfirmed") << DeliveryReason::KeyUnconfirmed << "Hyprland did not confirm the key.";
        QTest::newRow("clipboard") << DeliveryReason::ClipboardError << "The clipboard could not be used.";
        QTest::newRow("copy only") << DeliveryReason::CopyOnly << "A retry only fills the clipboard.";
    }
    void copiedAppendsEachReason() {
        QFETCH(DeliveryReason, reason);
        QFETCH(QString, why);
        QCOMPARE(english().describe(reason), why);
        QCOMPARE(english().copied("Fix grammar", reason).body, "Done — paste with Super+V. " + why);
    }

    void unconfirmedPasteTellsTheUserToLookFirst() {
        // "Done — paste with Super+V" would invite a second paste of a text
        // that may already be in the window.
        const Notice notice = english().copied("Fix grammar", DeliveryReason::PasteUnconfirmed, "hyprctl did not answer");
        QCOMPARE(notice.body, QString("The paste was not confirmed — check the window, then paste with Super+V if "
                                      "the text is missing (hyprctl did not answer)"));
        QCOMPARE(notice.urgency, Notice::Urgency::Normal);
        QCOMPARE(notice.timeoutMs, 10000);
        QVERIFY(notice.actions.isEmpty());
        QCOMPARE(english().describe(DeliveryReason::PasteUnconfirmed), QString("Hyprland did not confirm the paste."));

        const Notice russianNotice = russian().copied("Исправить", DeliveryReason::PasteUnconfirmed);
        QCOMPARE(russianNotice.body, QString("Вставка не подтверждена — проверь окно и вставь Super+V, если текста там нет"));
        QCOMPARE(russian().describe(DeliveryReason::PasteUnconfirmed), QString("Hyprland не подтвердил вставку."));
    }

    void describeOfNoReasonIsEmpty() {
        QVERIFY(english().describe(DeliveryReason::None).isEmpty());
        QVERIFY(english().describe(DeliveryReason::Cancelled).isEmpty());
    }

    void copiedAppendsTheDetailInParentheses() {
        const Notice notice = english().copied("Fix grammar", DeliveryReason::KeyRejected,
                                               "error: =[C]:-1:\nsend_key_state: key not found");
        QCOMPARE(notice.body, QString("Done — paste with Super+V. Hyprland did not accept the key. "
                                      "(error: =[C]:-1: send_key_state: key not found)"));
    }

    void copiedCutsALongDetail() {
        const QString detail = QString(300, 'x') + marker;
        const Notice notice = english().copied("Fix grammar", DeliveryReason::ClipboardError, detail);
        QVERIFY(!allText(notice).contains(marker));
        QVERIFY(notice.body.endsWith(')'));
        QVERIFY(notice.body.contains(singleLine(detail, 120)));
    }

    void noSelectionAndCancelledAreShortInfo() {
        const Notice none = english().noSelection("Fix grammar");
        QCOMPARE(none.headline, QString("Fix grammar"));
        QCOMPARE(none.body, QString("No text selected"));
        QCOMPARE(none.urgency, Notice::Urgency::Low);
        QCOMPARE(none.timeoutMs, 6000);
        QVERIFY(none.actions.isEmpty());

        const Notice cancelled = english().cancelled("Fix grammar");
        QCOMPARE(cancelled.headline, QString("Fix grammar"));
        QCOMPARE(cancelled.body, QString("Cancelled"));
        QCOMPARE(cancelled.urgency, Notice::Urgency::Low);
        QCOMPARE(cancelled.timeoutMs, 6000);
        QVERIFY(cancelled.actions.isEmpty());
    }

    void busyNamesTheRunningActionUnderFixer() {
        const Notice notice = english().busy("Translate");
        QCOMPARE(notice.headline, QString("Fixer"));
        QCOMPARE(notice.body, QString("Busy: Translate"));
        QCOMPARE(notice.urgency, Notice::Urgency::Low);
        QCOMPARE(notice.timeoutMs, 6000);
        QVERIFY(notice.actions.isEmpty());
    }

    void incompleteIsNormalForTenSeconds() {
        const Notice notice = english().incomplete("Fix grammar");
        QCOMPARE(notice.headline, QString("Fix grammar"));
        QCOMPARE(notice.body, QString("The answer is incomplete — it is in history"));
        QCOMPARE(notice.urgency, Notice::Urgency::Normal);
        QCOMPARE(notice.timeoutMs, 10000);
        QVERIFY(notice.actions.isEmpty());
    }

    void failedHasRetryWithTheHistoryId() {
        const Error error{ErrorCode::Timeout, "Gemini did not answer in 30 seconds.", {}};
        const Notice notice = english().failed("Fix grammar", error, "3f6c2c1e-8a41");
        QCOMPARE(notice.headline, QString("Fix grammar"));
        QCOMPARE(notice.body, QString("Gemini did not answer in 30 seconds."));
        QCOMPARE(notice.urgency, Notice::Urgency::Normal);
        QCOMPARE(notice.timeoutMs, 10000);
        QCOMPARE(notice.actions.size(), 1);
        QCOMPARE(notice.actions[0].label, QString("Retry"));
        QCOMPARE(notice.actions[0].command, (QStringList{"/usr/bin/fixer", "retry", "3f6c2c1e-8a41"}));
    }

    void failedWithoutAHistoryIdHasNoButton() {
        const Error error{ErrorCode::NoKey, "No Gemini API key is set. Run fixer key set.", {}};
        const Notice notice = english().failed("Fix grammar", error, {});
        QCOMPARE(notice.body, QString("No Gemini API key is set. Run fixer key set."));
        QVERIFY(notice.actions.isEmpty());
    }

    void withWindowAddsAnOpenButton() {
        const Error error{ErrorCode::Http, "HTTP 500: Internal error.", "500"};
        const Notice failed = english(true).failed("Fix grammar", error, "abc");
        QCOMPARE(failed.actions.size(), 2);
        QCOMPARE(failed.actions[0].label, QString("Retry"));
        QCOMPARE(failed.actions[1].label, QString("Open"));
        QCOMPARE(failed.actions[1].command, (QStringList{"/usr/bin/fixer", "open"}));
        QCOMPARE(english(true).incomplete("Fix grammar").actions.size(), 1);
        QVERIFY(english(false).incomplete("Fix grammar").actions.isEmpty());
    }

    void aResultLeftOnTheClipboardOffersTheWindowToo() {
        // Whenever the result is not in the window the user was typing in,
        // the place that shows it is one press away.
        for (const DeliveryReason reason : {DeliveryReason::None, DeliveryReason::WindowChanged,
                                            DeliveryReason::Terminal, DeliveryReason::PasteUnconfirmed}) {
            const Notice notice = english(true).copied("Fix grammar", reason);
            QCOMPARE(notice.actions.size(), 1);
            QCOMPARE(notice.actions[0].label, QString("Open"));
            QCOMPARE(notice.actions[0].command, (QStringList{"/usr/bin/fixer", "open"}));
            QVERIFY(english(false).copied("Fix grammar", reason).actions.isEmpty());
        }
        // A paste that went out leaves nothing to look for.
        QVERIFY(english(true).pasteSent("Fix grammar").actions.isEmpty());
        QVERIFY(english(true).noSelection("Fix grammar").actions.isEmpty());
    }

    void disclosureIsKeptForFifteenSeconds() {
        const Notice notice = english().disclosure();
        QCOMPARE(notice.headline, QString("Fixer"));
        QCOMPARE(notice.body, QString("Fixer sends the selected text to Google Gemini with your own API key."));
        QCOMPARE(notice.urgency, Notice::Urgency::Normal);
        QCOMPARE(notice.timeoutMs, 15000);
        QVERIFY(!notice.transient);
        QVERIFY(notice.actions.isEmpty());
    }

    // ---- describe(Error) ----

    void describeKeyRejectedAppendsTheDetail() {
        const Error error{ErrorCode::KeyRejected, "Hyprland did not accept the key.", "error: key not found"};
        QCOMPARE(english().describe(error), QString("Hyprland did not accept the key. error: key not found"));
    }

    void describeKeyRejectedDoesNotRepeatAQuotedDetail() {
        const Error error{ErrorCode::KeyRejected, "Hyprland did not accept the key: error: key not found.",
                          "error: key not found"};
        QCOMPARE(english().describe(error), QString("Hyprland did not accept the key: error: key not found."));
    }

    void describeOtherErrorsLeavesTheDetailOut() {
        const Error error{ErrorCode::Http, "HTTP 403: Permission denied.", "403"};
        QCOMPARE(english().describe(error), QString("HTTP 403: Permission denied."));
    }

    void describeCutsLongTextToOneLine() {
        const Error error{ErrorCode::KeyRejected, "Hyprland did not accept the key.",
                          "first\nsecond " + QString(400, 'y') + marker};
        const QString text = english().describe(error);
        QVERIFY(codePointCount(text) <= 200);
        QVERIFY(!text.contains('\n'));
        QVERIFY(!text.contains(marker));
        QVERIFY(text.startsWith("Hyprland did not accept the key. first second y"));

        const Error longMessage{ErrorCode::Http, "HTTP 500: " + QString(300, 'z') + marker + ".", {}};
        QVERIFY(codePointCount(english().describe(longMessage)) <= 200);
        QVERIFY(!english().describe(longMessage).contains(marker));
    }

    void noNoticeShowsALongDetailPastItsLimit() {
        const QString detail = QString(250, 'd') + marker;
        const Messages messages = english(true);
        const QList<ErrorCode> codes{ErrorCode::KeyRejected, ErrorCode::Clipboard, ErrorCode::Http,
                                     ErrorCode::Network,     ErrorCode::Keyring,   ErrorCode::Internal};
        for (const ErrorCode code : codes) {
            const Error error{code, "Something failed.", detail};
            QVERIFY2(!allText(messages.failed("Fix grammar", error, "id")).contains(marker),
                     qPrintable(errorCodeName(code)));
        }
        for (const DeliveryReason reason : {DeliveryReason::KeyRejected, DeliveryReason::ClipboardError})
            QVERIFY(!allText(messages.copied("Fix grammar", reason, detail)).contains(marker));
    }

    // ---- Russian ----

    void russianBodiesAreTheRussianTexts() {
        const Messages messages = russian();
        QCOMPARE(messages.working("Исправить").body, QString("Работаю…"));
        QCOMPARE(messages.working("Исправить").actions[0].label, QString("Отменить"));
        QCOMPARE(messages.pasteSent("Исправить").body, QString("Вставка отправлена"));
        QCOMPARE(messages.copied("Исправить", DeliveryReason::None).body, QString("Готово — вставь Super+V"));
        QCOMPARE(messages.noSelection("Исправить").body, QString("Нет выделенного текста"));
        QCOMPARE(messages.busy("Перевод").body, QString("Занято: Перевод"));
        QCOMPARE(messages.cancelled("Исправить").body, QString("Отменено"));
        QCOMPARE(messages.incomplete("Исправить").body, QString("Ответ неполный — он в истории"));
        const Error error{ErrorCode::Timeout, "Gemini did not answer in 30 seconds.", {}};
        const Notice failed = messages.failed("Исправить", error, "id");
        QCOMPARE(failed.actions[0].label, QString("Повторить"));
        QCOMPARE(failed.body, QString("Gemini не ответил за 30 секунд."));
        QCOMPARE(messages.working("Исправить").headline, QString("Исправить"));
    }

    void russianTranslatesTheFixedErrorMessages() {
        const Messages messages = russian();
        const QStringList fixedMessages{
            "No Gemini API key is set. Run fixer key set.",
            "Gemini did not answer in 30 seconds.",
            "The Gemini response could not be read.",
            "Gemini returned an incomplete response. The partial result is in history.",
            "There is no active window.",
            "The clipboard could not be written.",
            "The history entry could not be written.",
            "The result could not be saved to history. It is on the clipboard.",
        };
        for (const QString &message : fixedMessages) {
            const QString shown = messages.describe(Error{ErrorCode::Internal, message, {}});
            QVERIFY2(!shown.isEmpty() && shown != message, qPrintable(message));
        }
    }

    void russianTranslatesEverySentenceANoticeCanShow() {
        const Messages messages = russian();
        for (const QString &text : englishTexts) {
            if (text.contains("%1"))
                continue;
            const QString shown = messages.describe(Error{ErrorCode::Internal, text, {}});
            QVERIFY2(!shown.isEmpty() && shown != text, qPrintable(text));
        }
    }

    void sentenceThatCarriesAValueIsTranslatedAroundIt() {
        const QJsonObject catalog = readCatalog(":/i18n/ru.json");
        const Messages messages = russian();
        for (const Carried &carried : carriedSentences) {
            QVERIFY2(catalog.contains(carried.pattern), qPrintable(carried.pattern));
            QString expected = catalog.value(carried.pattern).toString();
            expected.replace("%1", carried.value);
            const QString shown = messages.describe(Error{ErrorCode::Internal, carried.sentence, {}});
            QCOMPARE(shown, expected);
            QVERIFY2(shown != carried.sentence, qPrintable(carried.sentence));
            QVERIFY2(shown.contains(carried.value), qPrintable(carried.sentence));
        }
    }

    void wholeSentenceInTheCatalogWinsOverThePatternItFits() {
        // "the keyring did not answer" is Fixer's own phrase, not a value from
        // outside, so the whole sentence has a translation of its own.
        const Error error{ErrorCode::Keyring,
                          "Fixer could not read the Gemini API key from the keyring: the keyring did not answer.", {}};
        QCOMPARE(russian().describe(error),
                 QString("Fixer не смог прочитать API-ключ Gemini из связки ключей: связка ключей не ответила."));
        const Error nothing{ErrorCode::EmptyAnswer, "Gemini returned no text (no text returned).", {}};
        QCOMPARE(russian().describe(nothing), QString("Gemini не вернул текст."));
    }

    void sentenceThatCarriesAValueStaysAsItIsInEnglish() {
        for (const Carried &carried : carriedSentences)
            QCOMPARE(english().describe(Error{ErrorCode::Internal, carried.sentence, {}}), carried.sentence);
    }

    void valueWithAPercentSignIsShownAsItIs() {
        const Error error{ErrorCode::ActionNotFound,
                          "There is no action named \"50%1-off%2\". Run fixer actions to see them.", {}};
        QCOMPARE(russian().describe(error), QString("Действия с именем «50%1-off%2» нет. Список действий — fixer actions."));
    }

    void keyRejectedInRussianKeepsHyprlandsAnswerOnce() {
        const Error error{ErrorCode::KeyRejected, "Hyprland did not accept the key: error: key not found.",
                          "error: key not found"};
        QCOMPARE(russian().describe(error), QString("Hyprland не принял нажатие клавиши: error: key not found."));
    }

    void headlineIsOneBoundedLineAndNeverEmpty() {
        const Messages messages = english();
        const QString longName = "Fix\ngrammar " + QString(200, 'x') + marker;
        const QString headline = messages.working(longName).headline;
        QVERIFY(codePointCount(headline) <= 80);
        QVERIFY(!headline.contains('\n'));
        QVERIFY(!headline.contains(marker));
        QVERIFY(headline.startsWith("Fix grammar x"));
        QCOMPARE(messages.failed(longName, Error{ErrorCode::Internal, "It failed.", {}}, {}).headline, headline);

        QCOMPARE(messages.working({}).headline, QString("Fixer"));
        QCOMPARE(messages.noSelection(" \n ").headline, QString("Fixer"));
        QCOMPARE(messages.working("Fix grammar").headline, QString("Fix grammar"));
    }

    void untranslatedErrorMessageIsShownAsItIs() {
        const Error error{ErrorCode::Http, "HTTP 429: Quota exceeded.", "429"};
        QCOMPARE(russian().describe(error), QString("HTTP 429: Quota exceeded."));
    }

    // ---- Catalogs ----

    void englishCatalogMapsEveryTextToItselfSorted() {
        const QJsonObject catalog = readCatalog(":/i18n/en.json");
        QVERIFY(!catalog.isEmpty());
        for (const QString &text : englishTexts)
            QVERIFY2(catalog.contains(text), qPrintable(text));
        for (auto entry = catalog.begin(); entry != catalog.end(); ++entry) {
            // A counted string of the window carries its plural forms; every
            // other text maps to itself.
            if (entry.key().contains("%n")) {
                const QJsonObject forms = entry.value().toObject();
                QCOMPARE(forms.keys(), (QStringList{"one", "other"}));
                for (const QJsonValue form : forms)
                    QVERIFY2(form.toString().contains("%n"), qPrintable(entry.key()));
                QCOMPARE(forms.value("other").toString(), entry.key());
                continue;
            }
            QCOMPARE(entry.value().toString(), entry.key());
        }
        const QStringList keys = keysInFileOrder(":/i18n/en.json");
        QCOMPARE(keys.size(), catalog.size());
        QStringList sorted = keys;
        sorted.sort();
        QCOMPARE(keys, sorted);
    }

    void russianCatalogTranslatesEveryEnglishKey() {
        const QJsonObject english = readCatalog(":/i18n/en.json");
        const QJsonObject russian = readCatalog(":/i18n/ru.json");
        QVERIFY(!russian.isEmpty());
        for (const QString &key : english.keys()) {
            const QJsonValue value = russian.value(key);
            if (key.contains("%n")) {
                // Russian counts with four forms.
                const QJsonObject forms = value.toObject();
                QCOMPARE(forms.keys(), (QStringList{"few", "many", "one", "other"}));
                for (const QJsonValue form : forms)
                    QVERIFY2(form.toString().contains("%n") && form.toString() != key, qPrintable(key));
                continue;
            }
            QVERIFY2(value.isString(), qPrintable(key));
            QVERIFY2(!value.toString().isEmpty(), qPrintable(key));
            QVERIFY2(value.toString() != key, qPrintable(key));
            QCOMPARE(placeholders(value.toString()), placeholders(key));
        }
        // No stray keys that English does not know.
        for (const QString &key : russian.keys())
            QVERIFY2(english.contains(key), qPrintable(key));
        QStringList keys = keysInFileOrder(":/i18n/ru.json");
        QStringList sorted = keys;
        sorted.sort();
        QCOMPARE(keys, sorted);
    }

    // ---- Localizer ----

    void englishLocalizerReturnsTheEnglishText() {
        const Localizer localizer("en");
        QCOMPARE(localizer.language(), QString("en"));
        QCOMPARE(localizer.t("Working…"), QString("Working…"));
        QCOMPARE(localizer.t("Not in any catalog"), QString("Not in any catalog"));
    }

    void unknownLanguageFallsBackToEnglish() {
        const Localizer localizer("xx");
        QCOMPARE(localizer.t("Working…"), QString("Working…"));
        const Localizer invalid("../ru");
        QCOMPARE(invalid.t("Working…"), QString("Working…"));
    }

    void regionalCodeFallsBackToTheBaseLanguage() {
        const Localizer localizer("ru-RU");
        QCOMPARE(localizer.t("Working…"), QString("Работаю…"));
    }

    void fallbackChainOverridesStepByStep() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        writeFile(dir.filePath("en.json"),
                  "{\"Hello\": \"Hello\", \"Only English\": \"Only English\", \"Base\": \"Base\"}");
        writeFile(dir.filePath("pt.json"), "{\"Hello\": \"Olá\", \"Base\": \"Base pt\"}");
        writeFile(dir.filePath("pt-BR.json"), "{\"Hello\": \"Oi\", \"Base\": \"\", \"Number\": 5}");

        const Localizer brazilian("pt-BR", dir.path());
        QCOMPARE(brazilian.language(), QString("pt-BR"));
        QCOMPARE(brazilian.t("Hello"), QString("Oi"));
        QCOMPARE(brazilian.t("Base"), QString("Base pt"));     // empty values are ignored
        QCOMPARE(brazilian.t("Number"), QString("Number"));     // so are values that are not strings
        QCOMPARE(brazilian.t("Only English"), QString("Only English"));
        QCOMPARE(brazilian.t("Missing"), QString("Missing"));

        const Localizer portuguese("pt", dir.path());
        QCOMPARE(portuguese.t("Hello"), QString("Olá"));

        const Localizer portugal("pt-PT", dir.path());
        QCOMPARE(portugal.t("Hello"), QString("Olá"));
    }

    void brokenCatalogIsIgnored() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        writeFile(dir.filePath("en.json"), "{\"Hello\": \"Hello\"}");
        writeFile(dir.filePath("de.json"), "not json at all");
        const Localizer localizer("de", dir.path());
        QCOMPARE(localizer.t("Hello"), QString("Hello"));
    }

    void detectLanguageReadsOmarchysFile() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString file = dir.filePath("language");
        writeFile(file, "pt-BR\nsecond line\n");
        QProcessEnvironment environment;
        environment.insert("LANG", "ru_RU.UTF-8");
        QCOMPARE(Localizer::detectLanguage(file, environment), QString("pt-BR"));
    }

    void aLanguageCodeHasOneSpelling_data() {
        QTest::addColumn<QString>("written");
        QTest::addColumn<QString>("canonical");
        QTest::newRow("plain") << "ru" << "ru";
        QTest::newRow("three letters") << "fil" << "fil";
        QTest::newRow("as Omarchy writes it") << "pt-BR" << "pt-BR";
        QTest::newRow("small region") << "pt-br" << "pt-BR";
        QTest::newRow("all capitals") << "PT-BR" << "pt-BR";
        QTest::newRow("an underscore") << "zh_cn" << "zh-CN";
        QTest::newRow("capital language") << "RU" << "ru";
        QTest::newRow("empty") << "" << "";
        QTest::newRow("one letter") << "r" << "";
        QTest::newRow("a word") << "russian" << "";
        QTest::newRow("a dash and nothing") << "ru-" << "";
        QTest::newRow("a region of one letter") << "ru-R" << "";
        QTest::newRow("a region of three") << "ru-RUS" << "";
        QTest::newRow("digits") << "es-419" << "";
        QTest::newRow("a line break after it") << "ru\n" << "";
        QTest::newRow("a line break before it") << "\nru" << "";
        QTest::newRow("a path") << "../ru" << "";
        QTest::newRow("spaces") << " ru" << "";
        QTest::newRow("letters that are not Latin") << QString::fromUtf8("ру") << "";
    }
    void aLanguageCodeHasOneSpelling() {
        QFETCH(QString, written);
        QFETCH(QString, canonical);
        QCOMPARE(canonicalLanguage(written), canonical);
    }

    void aLanguageFileWrittenByHandGivesTheSameLanguage_data() {
        QTest::addColumn<QByteArray>("contents");
        QTest::addColumn<QString>("expected");
        QTest::newRow("small region") << QByteArray("pt-br\n") << "pt-BR";
        QTest::newRow("capitals") << QByteArray("PT-BR\n") << "pt-BR";
        QTest::newRow("an underscore") << QByteArray("pt_BR\n") << "pt-BR";
        QTest::newRow("capital language, no line break") << QByteArray("RU") << "ru";
        QTest::newRow("spaces around it") << QByteArray("  uk \r\n") << "uk";
        // What is no code leaves the choice to the environment: French here.
        QTest::newRow("a region that is no region") << QByteArray("ru-RUS\n") << "fr";
        QTest::newRow("a very long line") << QByteArray(5000, 'r') << "fr";
        QTest::newRow("empty") << QByteArray("") << "fr";
    }
    void aLanguageFileWrittenByHandGivesTheSameLanguage() {
        QFETCH(QByteArray, contents);
        QFETCH(QString, expected);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString file = dir.filePath("language");
        writeFile(file, contents);
        QProcessEnvironment environment;
        environment.insert("LANG", "fr_FR.UTF-8");
        QCOMPARE(Localizer::detectLanguage(file, environment), expected);
        // And the catalogs are found under that one spelling.
        if (expected == "pt-BR") {
            QTemporaryDir catalogs;
            writeFile(catalogs.filePath("pt-BR.json"), "{\"Hello\": \"Olá\"}");
            QCOMPARE(Localizer(Localizer::detectLanguage(file, environment), catalogs.path()).t("Hello"),
                     QString::fromUtf8("Olá"));
        }
    }

    void detectLanguageIgnoresAnInvalidFile() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString file = dir.filePath("language");
        writeFile(file, "Russian please\n");
        QProcessEnvironment environment;
        environment.insert("LANG", "ru_RU.UTF-8");
        QCOMPARE(Localizer::detectLanguage(file, environment), QString("ru"));
    }

    void detectLanguageFromEachVariable_data() {
        QTest::addColumn<QString>("lcAll");
        QTest::addColumn<QString>("lcMessages");
        QTest::addColumn<QString>("lang");
        QTest::addColumn<QString>("expected");
        QTest::newRow("LC_ALL wins") << "ru_RU.UTF-8" << "de_DE.UTF-8" << "fr_FR.UTF-8" << "ru";
        QTest::newRow("LC_MESSAGES next") << "" << "de_DE.UTF-8" << "fr_FR.UTF-8" << "de";
        QTest::newRow("LANG last") << "" << "" << "fr_FR.UTF-8" << "fr";
        QTest::newRow("region kept") << "" << "" << "pt_BR.UTF-8" << "pt-BR";
        QTest::newRow("modifier dropped") << "" << "" << "sr_RS@latin" << "sr-RS";
        QTest::newRow("small region") << "" << "" << "pt_br.UTF-8" << "pt-BR";
        QTest::newRow("capital language") << "" << "" << "RU_ru.UTF-8" << "ru";
        QTest::newRow("a region of digits") << "" << "" << "es_419.UTF-8" << "es";
        QTest::newRow("a script and a region") << "" << "" << "zh_Hans_CN.UTF-8" << "zh";
        QTest::newRow("no language at all") << "" << "x_YZ.UTF-8" << "de_AT.UTF-8" << "de-AT";
        QTest::newRow("C is unset") << "C" << "" << "ru_RU.UTF-8" << "ru";
        QTest::newRow("POSIX is unset") << "POSIX" << "C.UTF-8" << "uk_UA.UTF-8" << "uk-UA";
        QTest::newRow("only C") << "C" << "C" << "C" << "en";
        QTest::newRow("nothing") << "" << "" << "" << "en";
    }
    void detectLanguageFromEachVariable() {
        QFETCH(QString, lcAll);
        QFETCH(QString, lcMessages);
        QFETCH(QString, lang);
        QFETCH(QString, expected);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QProcessEnvironment environment;
        if (!lcAll.isEmpty())
            environment.insert("LC_ALL", lcAll);
        if (!lcMessages.isEmpty())
            environment.insert("LC_MESSAGES", lcMessages);
        if (!lang.isEmpty())
            environment.insert("LANG", lang);
        QCOMPARE(Localizer::detectLanguage(dir.filePath("no-such-file"), environment), expected);
    }

    void detectLanguageUsesTheHomeFolderByDefault() {
        QTemporaryDir home;
        QVERIFY(home.isValid());
        QVERIFY(QDir(home.path()).mkpath(".config/omarchy"));
        writeFile(home.filePath(".config/omarchy/language"), "ru\n");
        QProcessEnvironment environment;
        environment.insert("HOME", home.path());
        QCOMPARE(Localizer::detectLanguage({}, environment), QString("ru"));
    }
};

QTEST_GUILESS_MAIN(MessagesTests)
#include "messages_tests.moc"
