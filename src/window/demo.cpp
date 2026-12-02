#include "demo.h"

#include <QList>

#include "actions.h"
#include "clock.h"
#include "history.h"
#include "starters.h"

namespace fixer {

namespace {

struct DemoOperation {
    int minutesAgo;
    const char *action;
    const char *windowClass;
    EntryStatus status;
    EntryStage stage;
    std::optional<DeliveryOutcome> delivery;
    const char *source;
    const char *result;
    const char *error;
};

const QList<DemoOperation> &operations() {
    static const QList<DemoOperation> list{
        {0, "Fix grammar", "chromium", EntryStatus::Running, EntryStage::Generation, std::nullopt,
         "we was thinking to move the meeting on thursday, is it ok for everybody?", "", ""},
        {4, "Fix grammar", "chromium", EntryStatus::Succeeded, EntryStage::Delivery, DeliveryOutcome::PasteSent,
         "i has went to the store yesterday and buyed three apple, but forgot the milk again",
         "I went to the store yesterday and bought three apples, but forgot the milk again.", ""},
        {17, "Translate to English", "org.mozilla.Thunderbird", EntryStatus::Succeeded, EntryStage::Delivery,
         DeliveryOutcome::Copied,
         "Добрый день! Подскажите, пожалуйста, когда будет готов отчёт за ноябрь?\nХочу успеть посмотреть его до "
         "пятничной встречи.",
         "Good afternoon! Could you please tell me when the November report will be ready?\nI would like to look "
         "through it before Friday's meeting.",
         ""},
        {55, "Make it shorter", "chromium", EntryStatus::Failed, EntryStage::Generation, std::nullopt,
         "This paragraph says the same thing three times over in slightly different words, and by the end of it "
         "nobody remembers what the point was supposed to be in the first place.",
         "", "HTTP 429: Resource has been exhausted (e.g. check quota)."},
        {190, "Summarize", "com.mitchellh.ghostty", EntryStatus::Succeeded, EntryStage::Delivery,
         DeliveryOutcome::Copied,
         "The release is planned in three steps.\n\nFirst the core: every command except the window, tested on a "
         "real desktop.\nThen the window: one list, two panes of text, every key shown on the bottom line.\nLast "
         "the package, so that installing is one command and removing leaves nothing behind but your own files.\n\n"
         "Each step ends with a check by hand, because a hotkey that pastes into the wrong place is worse than "
         "no hotkey at all.",
         "Three steps: the core commands, then the window, then the package. Each ends with a manual check.", ""},
        {1500, "Make it formal", "chromium", EntryStatus::Cancelled, EntryStage::Generation, std::nullopt,
         "hey, can u send me that file when u get a sec? thx", "", ""},
        {2950, "Fix grammar", "org.mozilla.Thunderbird", EntryStatus::Interrupted, EntryStage::Generation, std::nullopt,
         "Their going to announce the results tomorow morning.", "", ""},
        {4400, "Fix grammar", "chromium", EntryStatus::Succeeded, EntryStage::Delivery, DeliveryOutcome::PasteSent,
         "Thanks for you're patience, we will came back to you shortly.",
         "Thanks for your patience; we will come back to you shortly.", ""},
    };
    return list;
}

} // namespace

bool writeDemoFiles(const Paths &paths) {
    SystemClock clock;
    HistoryStore store(paths.historyDir, clock);
    const QDateTime now = clock.now();
    for (const DemoOperation &operation : operations()) {
        HistoryEntry entry = store.begin();
        entry.createdAt = now.addSecs(-60LL * operation.minutesAgo);
        entry.action.file = "demo";
        entry.action.name = QString::fromUtf8(operation.action);
        entry.action.promptTemplate = "{text}";
        entry.action.modelName = "models/gemini-3.6-flash";
        entry.windowClass = QString::fromUtf8(operation.windowClass);
        entry.sourceText = QString::fromUtf8(operation.source);
        entry.result = QString::fromUtf8(operation.result);
        entry.errorMessage = QString::fromUtf8(operation.error);
        entry.status = operation.status;
        entry.stage = operation.stage;
        entry.delivery = operation.delivery;
        if (!store.save(entry).ok())
            return false;
    }
    // The status line counts the actions, so there are some to count.
    const ActionStore actions(paths.actionsDir);
    if (!actions.ensureFirstRun().ok())
        return false;
    for (const Action &action : starterActions()) {
        if (!actions.save(action, true).ok())
            return false;
    }
    return true;
}

SecretLookup DemoServices::lookupKey() {
    return SecretLookup{SecretLookup::Source::Keyring, "demo", std::nullopt};
}

VoidResult DemoServices::storeKey(const QString &) {
    return success();
}

Result<QStringList> DemoServices::listModels(const QString &) {
    QStringList models;
    for (int index = 0; index < 42; ++index)
        models << QString("models/demo-%1").arg(index);
    return models;
}

VoidResult DemoServices::copyText(const QByteArray &) {
    return success();
}

bool DemoServices::start(const QString &, const QStringList &) {
    return true;
}

Result<bool> DemoServices::cancelRun() {
    return false;
}

} // namespace fixer
