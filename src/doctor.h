#pragma once

#include <QJsonObject>
#include <QList>
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>

#include "desktop.h"
#include "paths.h"
#include "secrets.h"

namespace fixer {

struct DoctorCheck {
    QString id;       // "session", "compositor", "clipboard", "keys", "keyring", "key", "config", "texts", "actions", "notifications", "window", "run"
    CheckLevel level = CheckLevel::Ok;
    QString message;  // what was found, one English sentence
    QString hint;     // what to do about it; empty when nothing
};

struct DoctorReport {
    QList<DoctorCheck> checks;

    bool ok() const;              // no check is a Problem
    // One line per check, "ok       compositor     Hyprland 0.56.2 with the Lua
    // configuration.", a hint line under a check that has one, and a last
    // line that says what to do next on the way to a working hotkey.
    QStringList lines() const;
    QJsonObject toJson() const;   // {"ok": true, "checks": [{"id", "level": "ok" | "warning" | "problem", "message", "hint"}]}
};

struct DoctorDeps {
    Desktop *desktop = nullptr;
    SecretStore *secrets = nullptr;
    Paths paths;
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    bool hasWindow = false;   // this copy of Fixer has its window program
};

// `fixer doctor`: every check at once, read-only. It presses no key, does not
// touch the clipboard and creates no file.
//
//   session, compositor, clipboard, keys
//                  Desktop::diagnose(), copied as they are. The doctor itself
//                  knows nothing about Hyprland.
//   keyring        the keyring answered (SecretStore::lookup() without an
//                  error); a Problem only when there is also no key from the
//                  environment
//   key            where the Gemini key comes from (keyring or GEMINI_API_KEY),
//                  or a Problem with the hint to run fixer key set
//   config         config.json parses; unknown keys are a Warning. When there
//                  is a window.json, the same for it, except that a mistake
//                  in it is only a Warning: it never stops a run
//   texts          only when the user has catalogs of their own in i18n: how
//                  many there are, or a Warning for each one that cannot be
//                  used (not valid JSON, with the line; not named after a
//                  language; too large)
//   actions        how many actions there are and how many are enabled; every
//                  file that does not parse is a Warning naming file and line;
//                  no folder or no action is a Warning with the hint to run
//                  fixer actions
//   notifications  which program shows notifications (omarchy-notification-send
//                  with buttons, notify-send without, or none: a Warning)
//   window         whether the window program is there for fixer open; a
//                  Warning without it
//   run            whether a run is in progress right now
DoctorReport runDoctor(const DoctorDeps &deps);

} // namespace fixer
