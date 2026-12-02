#pragma once

#include <QString>

#include "paths.h"
#include "services.h"

namespace fixer {

// `fixer open --demo`: the window on made-up operations, for a screenshot or
// for trying a change to its looks. The user's window.json and catalogs still
// apply, since looks are the point; their history, actions, key and clipboard
// are not touched: the operations are written to a folder of their own, and
// the keyring, Gemini and the clipboard are stand-ins that always answer.

// Writes the made-up operations into `paths.historyDir` and a few actions
// into `paths.actionsDir`. False when a folder could not be written.
bool writeDemoFiles(const Paths &paths);

class DemoServices final : public WindowServices {
public:
    SecretLookup lookupKey() override;
    VoidResult storeKey(const QString &key) override;
    Result<QStringList> listModels(const QString &key) override;
    VoidResult copyText(const QByteArray &utf8) override;
    bool start(const QString &program, const QStringList &arguments) override;
    Result<bool> cancelRun() override;
    void tidyHistory() override {}
    void stopRequests() override {}
};

} // namespace fixer
