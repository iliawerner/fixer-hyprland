#pragma once

#include <QString>
#include <QStringList>

namespace fixer {

// The command line, in the shape of Omarchy's own apps (Hype, Signed):
//
//   fixer run <action> [--json] [--quiet]  --quiet shows no notification
//   fixer cancel
//   fixer last [--copy] [--json]
//   fixer retry [<id>] [--json]
//   fixer actions [--json]                 list the actions and the files that do not parse
//   fixer actions new <name>               create <name>.txt from a template; open it in $VISUAL or $EDITOR when run in a terminal
//   fixer actions import <file> [--update] import the Mac version's actions ("-" reads stdin)
//   fixer actions export [<file>] [--force] write them as the Mac version's JSON, to stdout without a file
//   fixer actions starter                  add the starter actions that are not there yet; existing files are never overwritten
//   fixer key set | check | clear
//   fixer binds [--json]
//   fixer doctor [--json]
//   fixer history [--json] [--limit <n>]
//   fixer history clear
//   fixer config [--json]                  every file Fixer reads and every setting in effect
//   fixer config init                      write config.json and window.json with every setting commented out
//   fixer open [<window options>]          become the window program; the one command that needs a display
//   fixer help [<command>]
//
// Conventions: exit code 0 or 1; errors are plain English sentences on stderr;
// --json prints one JSON object on stdout; output is English and never
// translated; nothing but `open` needs a display.
//
// Housekeeping every command shares:
// - `run`, `actions`, `actions new`, `actions starter` and `binds` call
//   ActionStore::ensureFirstRun(), so a fresh install has its first action.
//   `actions import` does not: an import into an empty folder is the user's
//   own first content, and a starter would take the name of their action.
//   `run` first asks the desktop whether it can work at all and creates
//   nothing when it cannot. `doctor` never creates anything.
// - A hotkey has no terminal. When `run` or `retry` cannot even start (a bad
//   config.json, an actions folder that cannot be created), the reason is
//   shown as a notification as well as printed, unless --quiet.
// - `last` and `history` first bring history up to date:
//   HistoryStore::markInterrupted() with the history id of runningRun() (empty
//   when no run is alive; skipped when a run is alive and has no id yet), then
//   purgeExpired(retention_days), unless retentionIsKnown() says the
//   retention is in doubt. `run` and `retry` do the same inside the Runner.
// - `run` and `retry` install a SignalCanceller, so `fixer cancel` and Ctrl+C
//   stop them cleanly. `cancel` exits 0 when it stopped a run and 1 with
//   "Nothing is running." when there was none.
// - `key set` reads the key from stdin when it is not a terminal, otherwise
//   it prompts without echo. The key is never an argument.
// - `open` passes its arguments to the window program untouched. Without
//   arguments, and with a Fixer window already open, it gives that window the
//   focus instead of opening a second one.
// - `config` and `doctor` never create a file; `config init` creates the two
//   settings files and never replaces one that is there.

// True for the command words above. Usable before any Qt object exists.
bool isCliCommand(const QString &word);

// The list of commands, for `fixer help` and bare `fixer`.
QString cliSummary();

// Runs a command. arguments[0] is the program name, arguments[1] the command
// word. Returns the process exit code. Needs a QCoreApplication.
int runCli(const QStringList &arguments);

} // namespace fixer
