# Fixer for Hyprland: architecture

What Fixer does is in the [guide](GUIDE.md). This file says how the code is
built to do it. The headers in `src/` are the contract of each module;
read the header before its `.cpp`.

## Shape

Two programs in one package. `fixer` is every command: a short process each
time, no daemon. A hotkey runs `fixer run <action>`, which reads the selection
of the focused window, asks Gemini, pastes the answer back and exits.
`fixer-window` is the window; `fixer open` turns into it.

- `main.cpp` builds a `QCoreApplication` and hands the arguments to `cli`. No
  command needs a display, and no GUI library is linked: each one would be time
  between the key press and the request.
- The window is a program of its own for that reason, and it is a measured
  one: with Qt Quick linked into `fixer`, every start loaded 26 more libraries
  and took 16 to 18 ms instead of 7.5 ms on the machine this is built on. The
  user never sees the second program: they type `fixer open`, and the package
  installs both (`/usr/bin/fixer`, `/usr/lib/fixer/fixer-window`).
- A run is plain sequential code. The only event loop is a local one inside
  `QtHttpTransport`, for the duration of the request.
- Everything that can block is bounded: programs by `ProcessSpec::timeoutMs`,
  waits by `Clock`, the request by 30 seconds.
- A run stops on SIGINT, SIGTERM or SIGHUP (`fixer cancel` sends SIGTERM). The
  signal sets a `CancelToken`; steps look at it between themselves, and the
  request aborts at once.

## Modules

| File | What it owns | Talks to |
| --- | --- | --- |
| `result.h` | `Error`, `ErrorCode`, `Result<T>` | – |
| `types.h` | Shared enums and the strings they are stored as | – |
| `paths.h` | Where files live; private folders; atomic writes | – |
| `jsonc.h` | Settings files: JSON with comments and trailing commas; the commented file `fixer config init` writes | – |
| `config.h` | `config.json` and the fixed timings | jsonc |
| `windowconfig.h` | `window.json`: the window's font, sizes, colors and keys, and the list of its commands | jsonc |
| `clock.h` | Time, replaceable in tests | – |
| `process.h` | The only way to start a program | – |
| `cancel.h` | `CancelToken`, signals | – |
| `textutil.h` | Slugs, validation, one-line text, the sentinel | – |
| `log.h` | Step timings under `FIXER_DEBUG` | – |
| `desktop.h` | The interface to the desktop: window, keys, clipboard | – |
| `hyprland.h` | `Desktop` for Hyprland: `hyprctl`, `wl-copy`, `wl-paste` | process, config, keycodes |
| `keycodes.h` | The key codes of Latin c and v from the keyboard layouts | libxkbcommon |
| `capture.h` | The confirmed copy; reading the selection | desktop, clock, cancel |
| `delivery.h` | Paste, or leave on the clipboard | desktop, capture, clock |
| `actions.h` | Action files, the prompt and the output text | paths |
| `starters.h` | The ten starter actions | actions |
| `macimport.h` | Import from and export to the Mac version's JSON | actions |
| `http.h` | One blocking HTTP exchange | cancel |
| `gemini.h` | The Gemini request and how its answer is read | http |
| `secrets.h` | The API key: keyring or environment | process |
| `history.h` | One JSON file per operation; retention; interrupted runs | clock, paths |
| `notify.h` | The run's notification | process |
| `lock.h` | One run at a time; who is running | paths |
| `localizer.h`, `messages.h` | The words of the notifications, translated | notify, delivery |
| `runner.h` | One run, in order | all of the above |
| `doctor.h`, `binds.h` | `fixer doctor`, `fixer binds` | process, actions |
| `open.h` | Where the window program is; finding and focusing a window that is already open | process, hyprland |
| `cli.h` | Commands, wiring of the real implementations | all |

The window's code is in `src/window/` and links the core above, so it reads
history, settings and the key with the same code as the commands:

| File | What it owns | Talks to |
| --- | --- | --- |
| `theme.h` | Colors, font, sizes: the Omarchy theme followed live, `window.json` laid over it | windowconfig |
| `translator.h` | The window's language, followed live: Omarchy's `Translator` on Fixer's catalogs | localizer |
| `historymodel.h` | The list of operations and the selected one | history, background |
| `services.h` | Everything outside the process: keyring, Gemini, clipboard, other programs | secrets, gemini, hyprland, lock |
| `background.h` | Work that blocks, off the window's thread | – |
| `backend.h` | What each command of the window does; the state of the key; the bottom line | all of the above |
| `app.h` | Puts the parts together, loads the QML (built-in or the user's), `--grab`, `--eject` | all of the above |
| `demo.h` | `--demo`: made-up operations and stand-in services | history, actions |
| `watch.h` | Watching files that are replaced, and files that do not exist yet | – |
| `*.qml` | Layout and key handling, nothing else | theme, translator, history, backend |

`runner` depends only on interfaces (`Desktop`, `ModelClient`, `SecretStore`,
`Notifier`, `RunLock`, `HistoryStore`, `Clock`), so every scenario of a run is
tested without a desktop or a network. Support for another desktop is another
implementation of `Desktop`.

## Rules for all code

1. **The user's text is private.** The selection, the prompt, the answer and
   window titles appear only in memory, on a program's stdin, in the HTTP body
   and in history files. Never in a program's arguments, an environment
   variable, a log line, a debug step, a notification or an `Error`. The API
   key appears only in memory, in the keyring and in one HTTP header.
2. **Errors are values.** Functions return `Result<T>` or a result struct; no
   exceptions. `Error::message` is one English sentence ending with a period,
   safe to show and to store. Text that came from a tool or a server passes
   through `singleLine()` before it goes into a message or detail.
3. **Programs run only through `ProcessRunner`**, with a timeout. `wl-copy` is
   always run with `discardOutput` when it copies or clears, because it leaves
   a child that owns the selection and would keep our pipes open; only
   `wl-copy --help` (for `fixer doctor`) is read.
4. **Time only through `Clock`.** No `QThread::sleep`, no `QElapsedTimer`
   outside `SystemClock`.
5. **Files are written with `writeFileAtomically()`**; folders that hold user
   text are made with `ensurePrivateDirectory()`.
6. **Command output is English and is not translated**, like the commands of
   Omarchy's own apps: one sentence per error on stderr, exit code 0 or 1,
   `--json` prints one JSON object with camelCase keys. Only notifications go
   through `Localizer`.
7. **Style**: C++20, Qt 6 Core and Network only, everything in `namespace
   fixer`, flat `src/`, `#pragma once`, four spaces, `m_` for members, plain
   string literals. Comments say why, in full sentences. No new dependencies.
8. **A new file needs no CMake change**: `src/*.cpp` and `tests/*_tests.cpp`
   are globbed.

## The desktop protocol (checked on Hyprland 0.56.2, wl-clipboard 2.3.0, Omarchy 4.5)

**Window.** `hyprctl activewindow -j` prints an object; Fixer reads `address`
(`"0x55e428008a70"`), `class`, `title` and `tags` (array of strings; a dynamic
tag ends in `*`, which is stripped). No `address`, or output that is not an
object, means there is no active window. Omarchy tags terminals `terminal`.

**Keys.** A press is one call, so the window check and the press cannot be
separated:

```text
hyprctl dispatch '(function() local w = hl.get_active_window(); if w and tostring(w.address) == "0x55e428008a70" then return hl.dsp.send_key_state({ mods = "CTRL", key = "code:54", state = "down" }) end end)()'
```

and the release is unconditional:

```text
hyprctl dispatch 'hl.dsp.send_key_state({ mods = "CTRL", key = "code:54", state = "up" })'
```

A release that hyprctl does not confirm with `ok` is sent once more.
`WindowChanged` proves nothing was pressed, so nothing is released. After
every other answer to a press the key is released: a key left down repeats in
the user's window.

hyprctl answers on **stdout**: `ok` with exit code 0 when the key went out;
otherwise `error: …` with exit code 7. When the window does not match, the
expression returns nothing and the answer contains `expected a dispatcher`:
that is `WindowChanged`. Any other error answer (for example `error: =[C]:-1:
send_key_state: key not found`) is `Rejected`. A hyprctl that does not answer
in time, answers nothing or ends abnormally is `Unconfirmed`: nobody knows
whether the key went down. A Copy press that is unconfirmed is waited on like
any other; when the copy arrives it was a press and the run goes on, and when
nothing arrives the run says "Hyprland did not confirm the key" (reason
`keyUnconfirmed` in delivery) instead of guessing "nothing is selected" or
claiming a refusal nobody saw. A Paste press that is unconfirmed leaves the
result on the clipboard with the reason `pasteUnconfirmed`, and the
notification tells the user to look at the window before pasting again. Once
the result has been placed for the paste it is on the clipboard whatever the
answer to the press is, so those outcomes stay "copied" even when the write
that removes the sensitive mark fails. The address is checked against
`^0x[0-9a-fA-F]{1,16}$` and a key spec against `^code:[0-9]{1,4}$` before
either is placed in the expression; the patterns are matched in full, so a
trailing line break does not pass. Modifiers are `CTRL` or `CTRL SHIFT`.

**Key codes.** Keys are named by code because Hyprland resolves a key *name*
only in the active layout of the last used keyboard: `C` is not found under a
Russian layout or after a virtual keyboard typed. `hyprctl devices -j` lists
`keyboards[]` with `rules`, `model`, `layout` (`"us,ru"`), `variant`,
`options` and `main`; the main keyboard's layouts go to libxkbcommon, and the
key is the one that gives `c` (or `v`) at level 0 in the first layout that has
it. Without libxkbcommon, or on failure, 54 and 55.

Known and not solved: after a synthetic key Hyprland tells the application
"no modifiers, first layout, no Caps or Num Lock" and corrects that only on the
next real modifier key or focus change. See "Open risks".

**Clipboard.**

| Need | Command |
| --- | --- |
| text on the clipboard | `wl-paste --no-newline --type text` (exit code 0); a non-zero exit (for example with `Nothing is copied` or `Clipboard content is not available as` on stderr) means "no text", not an error; only a program that did not start or timed out is one |
| what is offered | `wl-paste --list-types`, one type per line |
| other content | `wl-paste --type <mime>` |
| primary selection | the same with `--primary` |
| set text | `wl-copy --type text/plain;charset=utf-8 [--sensitive]`, text on stdin |
| set other content | `wl-copy --type <mime> [--sensitive]`, data on stdin |
| empty the clipboard | `wl-copy --clear` |

`--sensitive` (wl-clipboard 2.2 or newer) keeps an entry out of clipboard
managers; Omarchy's history honours it. A text write is followed by a read
until the clipboard shows it, at most `timing::clipboardWriteMs`. Saving a
non-text clipboard picks one type: `text/uri-list` (copied files paste as
files again), then `image/png`, then another `image/*`, then the first
offered. A clipboard that offers a file list is saved that way even when it
also offers plain text.

**Notifications.** On Omarchy, `omarchy-notification-send --app-name Fixer -u
low|normal|critical -t <ms> [-r <id>] -p [--transient] <headline> [<body>]
[--action <label> <program> <word>...]...` (at most three actions, each word a
separate argument). `-p` prints the id; `-r` replaces. The shell runs a
button's command itself. Elsewhere, `notify-send -a Fixer -u <level> -t <ms>
[-r <id>] -p [-e] <headline> [<body>]`, without buttons.

Omarchy's helper reads options until the first word that is not one, and that
word is the headline; it has no `--`. A headline or body that begins with a
dash is therefore passed with the hyphen U+2010 in its place, so an action
named `-p` cannot become an option. `Notifier::flush()` says whether the last
notice was handed over; the one-time note about Google is marked as shown only
then.

The words of a notification are translated; an error's sentence is looked up
in the catalog as a whole, and a sentence that carries a value (an action's
name, a number, a tool's answer) through its pattern with `%1` in
`messages.cpp`. A sentence that is in neither is shown in English.

**Keyring.** `secret-tool lookup app fixer provider gemini` prints the key and
exits 0; exit 1 with nothing on stderr means none is stored; anything on
stderr, a timeout or another exit code is a keyring problem. `secret-tool store --label="Fixer
Gemini API key" app fixer provider gemini` reads the key from stdin.
`secret-tool clear app fixer provider gemini` removes it.

## Text rules (from the Mac version, with the SPEC's changes)

- **Prompt.** Every literal `{text}` in the action's prompt is replaced by the
  selection in one pass (a `{text}` inside the selection stays). Nothing is
  trimmed. Without `{text}` the prompt is sent as it is; the selection is not
  appended (the Mac version appends it; this is deliberate).
- **Output.** Replace: the answer. Append with a source: source, one `\n`,
  answer. Append without a source: the answer. The answer is never trimmed.
- **History `result`** holds the composed output; for an incomplete answer it
  holds the raw partial answer and the stage stays `generation`.
- **Gemini answer**, in this order:

  | Condition | Result | `Error::message` |
  | --- | --- | --- |
  | status is not 200 | `Http` | `HTTP <code>: <message>`, where `<message>` is `error.message` of a JSON body, else the first 300 characters of the body |
  | body is not the expected JSON | `EmptyAnswer` | `The Gemini response could not be read.` |
  | `promptFeedback.blockReason` set and no candidates | `EmptyAnswer` | `Gemini returned no text (blocked: <reason>).` |
  | no first candidate | `EmptyAnswer` | `The Gemini response could not be read.` |
  | joined text is empty | `EmptyAnswer` | `Gemini returned no text (<finishReason or "no text returned">).` |
  | text, and `finishReason` present and not `STOP` | `Incomplete` | `Gemini returned an incomplete response. The partial result is in history.` |
  | text, `finishReason` `STOP` or absent | success | – |

  Text is `candidates[0].content.parts[*].text` joined without a separator;
  parts without `text` are skipped.
- **Other messages**: `No Gemini API key is set. Run fixer key set.` ·
  `Fixer could not read the Gemini API key from the keyring: <detail>.` (and
  `could not store … in the keyring` / `could not remove … from the keyring`) ·
  `Invalid model id: "<id>".` · `Gemini did not answer in 30 seconds.` ·
  `Could not reach Gemini: <transport error>.`
- **Models list** (`fixer key check`): `GET <base>/v1beta/models?pageSize=1000`
  with the same header; the ids are `models[*].name`.

## Files

**Action**, `~/.config/fixer/actions/<name>.txt`: see `actions.h`.

**Settings**, `~/.config/fixer/config.json`: a flat object with the snake_case
keys listed in `config.h`. **Window settings**, `~/.config/fixer/window.json`:
the same shape, keys in `windowconfig.h` (`color_<role>`, `key_<command>` and
a few plain ones). Both are read through `jsonc.h`: comments (`//`, `/* */`)
and a comma after the last element are blanked out before Qt parses the text,
position for position, so a parse error names the right line, and names it in
the error's message, which is the sentence every command and the hotkey's
notification print. Only an ordinary file of at most a megabyte is opened
(`readSmallFile()`): a named pipe left in the settings folder would otherwise
hold a hotkey's run for ever. A link that leads nowhere is not a missing
file, whether the link is the file (`isThere()`) or a folder above it
(`lookProblem()`; GNU stow links `~/.config/fixer` whole): settings kept in a
place that is not mounted today are unknown, and a run that took the defaults
instead would delete history its owner set to keep. (An empty folder that
is a mount point with nothing mounted on it cannot be told from a settings
folder without a file, and counts as one.) Every command and the
window stop there and say which path is in the way. A file with nothing in
it (an editor that died while saving) is a mistake for the same reason; only
`{}` and no file at all mean the defaults.

Deleting by age needs more than a `Config` that loaded: `retentionIsKnown()`
(`config.h`) is asked by the three places that delete (the end of a run,
`last` and `history`, the window's tidying), and says no in two cases. One is
a key that reads like `retention_days` misspelt (`Config::retentionLookalike`:
the same letters in another spelling, a slip of the finger away, or a key
about days). Unknown keys are otherwise ignored, and ignoring this one would
delete at thirty days what its owner meant to keep longer. The other is a
`config.json` that was missing when it was read (`Config::fileMissing`) and
is there again when history is about to be cleaned up, or whose folder
changed in the last ten seconds: several editors save by moving the old file
out of the way and writing a new one, and `stow -R` takes a link away before
it puts it back, so for a moment a command reads the defaults of a file that
exists. Nothing is deleted then; the next command asks again. `fixer doctor`,
`fixer config` and the window say when a key keeps history from being cleaned
up. Each struct
describes its own settings
(`describe()`: key, meaning, value, default), and that one list is what
`fixer config` prints and what `fixer config init` writes, commented out, one
line per setting however long its value. A test reads the written file back
as it is, with every line uncommented, and with each single line uncommented
in turn, and expects the defaults and a valid file every time.

**Catalogs**, `~/.config/fixer/i18n/<language>.json`: the user's own wording,
read after the built-in `:/i18n` catalogs in the same fallback order (English,
base language, regional) and winning over them. They are read like the
settings files, comments included. Notifications read them at every run
(`Localizer`), the window follows them live (`Translator`). Command output
never uses them. A catalog that cannot be used is ignored where it is read,
because a wording must never stop a run; `userCatalogProblems()` is what
tells its owner, through `fixer doctor`, `fixer config` and the window. That
includes a file whose name would never be opened (`ru.JSON`, `pt-br.json`):
a catalog is read under one name only, the language with its region in
capitals as Omarchy writes it, also when the language itself was written
`pt-br` by hand. `canonicalLanguage()` gives that one spelling, and
`Localizer::detectLanguage()` returns nothing else, so the catalogs, the
plural forms and the formats of dates and numbers agree on the language. A
language with a region the plural rules do not list (`ru-UA`, `es-AR`) counts
like the language without it.

**The user's window**, `~/.config/fixer/window/*.qml`: see "The window" below.

**History entry**, `~/.local/state/fixer/history/<yyyyMMddTHHmmsszzzZ>-<id>.json`
(folder 0700, file 0600, replaced atomically). Keys that the Mac version also
has keep its names and values. Optional keys are left out when empty.

```json
{
  "id": "3f6c2c1e-8a41-4c0e-9d0b-5a1f0e7c2b90",
  "createdAt": "2026-11-30T14:03:55.123Z",
  "updatedAt": "2026-11-30T14:03:57.480Z",
  "action": {
    "file": "fix-grammar",
    "id": "7B0E6C1A-3F52-4D8E-9A41-5C2D8E0F1B36",
    "name": "Fix grammar",
    "promptTemplate": "Fix grammar…: {text}. Return only the corrected text.",
    "modelName": "models/gemini-3.6-flash",
    "outputMode": "Replace"
  },
  "source": { "windowClass": "chromium", "windowTitle": "…" },
  "sourceText": "…",
  "prompt": "…",
  "result": "…",
  "errorMessage": "…",
  "status": "succeeded",
  "stage": "delivery",
  "delivery": "pasteSent",
  "retryOf": "…",
  "pid": 12345
}
```

Required on read: `id`, `createdAt`, `updatedAt`, `action` (with `name`,
`promptTemplate`, `modelName`, `outputMode`), `status`, `stage`. `sourceText`
is always written (empty when nothing was read); `action.id`, `source`,
`prompt`, `result`, `errorMessage`, `delivery`, `retryOf` are optional;
`action.file` and `pid` are always written and optional on read. Dates
are ISO 8601 UTC with milliseconds (the Mac version stores seconds since 2001;
histories are not exchanged).

**Run file**, `$XDG_RUNTIME_DIR/fixer/run.json`: `{"pid", "action",
"historyId"}`, beside the lock file `run.lock`. The folder is 0700. Without
`XDG_RUNTIME_DIR` both live in `<state folder>/run`, never in the shared
`/tmp`. Only a run takes the lock. The commands that ask whether a run is in
progress (`cancel`, `doctor`, `last`, `history`) read the lock file and never
take it. They believe it only when it was written on this machine since its
last start (the machine id and boot id QLockFile records), names a live
process that is still the program that wrote it, and lies in a folder that is
the user's own and that nobody else can write to. For machine, boot and
process this follows the judgement QLockFile itself makes when a run takes the
lock (the file is read as text, as Qt reads it); the probe is stricter only
about the folder and about a lock from another machine, which is never
believed, and nobody is signalled on its word.

**Mac actions JSON** (`fixer actions import` / `export`): an array of objects
with `id` (upper-case UUID), `kind` (`"text"` or `"dictation"`), `name`,
`shortcutName`, `promptTemplate`, `modelName`, `outputMode` (`"Replace"` or
`"Append"`), `isEnabled`, `voiceActivationMode` (`"toggle"` or `"hold"`).
Missing or mistyped keys take the Mac defaults: `kind` `"text"`, `name` `"New
action"`, `promptTemplate` `"Fix grammar and phrasing: {text}"`, `modelName`
`"models/gemini-3.6-flash"`, `outputMode` `"Replace"`, `isEnabled` true. An
element is the Dictation action when `kind` is `"dictation"` or its `id` equals
`D1C7A710-0000-4000-8000-000000000001` in any case. Export writes all nine
keys, `kind` `"text"`, `voiceActivationMode` `"toggle"`, a fresh UUID string as
`shortcutName`, and a fresh UUID for an action without an `id`.

## One run, with its time budget

`runner.h` lists the steps. On the way to the request Fixer spends roughly:
lock and action file 2 ms, active window 5 ms, keyring 20–40 ms, key codes 5
ms, capture about 90 ms (save the clipboard, sentinel, press, poll, release,
window check, restore), history entry 1 ms, notification started and not
waited for. The target is under 300 ms from the hotkey to the request.

After the answer: window check, save the clipboard, confirmed copy (about 80
ms), result on the clipboard, Paste, then `paste_settle_ms` before the
previous clipboard goes back; the text is already in the window by then.

The clipboard between the steps: capture puts the previous content back before
it returns, so during the request the clipboard is the user's own. Delivery
saves the clipboard before its own confirmed copy and restores it after the
paste.

A window that may have got the Copy key and had not answered when the wait
ended may answer a moment later, and that late copy would replace what Fixer
has just put on the clipboard. `ConfirmedCopy::lateCopyPossible` says when
this can happen: after a timeout, after a cancellation or a clipboard error
during the wait, and after a key Hyprland rejected or never confirmed.
`guardAgainstLateCopy()` then watches the clipboard for
`timing::lateCopyGraceMs` wherever the user would lose something: when a
capture ends the run (their own clipboard) and when a verification copy does
not come (the result left for a paste by hand, or their own clipboard after a
cancellation). Capture and delivery only say what has to be protected
(`CaptureResult::restored`, `DeliveryResult::toGuard`); the runner does the
watching after it has shown the notification, so nothing the user sees is
delayed. A run that goes on without a source (an Append action without
`{text}`) is not held up for it; there a late copy can still take the place of
the previous clipboard.

Where Fixer cannot work: outside Hyprland (`ErrorCode::Unsupported`) the run
is refused without a notification and nothing is created, not even the first
action. In a Hyprland session where a program is missing
(`ErrorCode::MissingTool`) the refusal is also shown as a notification, because
a hotkey has no terminal. The same holds for a `config.json` that cannot be
used.

Housekeeping: every run and retry ends by deleting expired history; `fixer
last` and `fixer history` mark dead runs interrupted and delete expired
entries before they list anything (see `cli.h`). Expired entries are deleted
only when `retentionIsKnown()` agrees (see "Files").

## The window

`fixer-window` is a Qt Quick program. It shows the history folder and does
four things to it (copy, repeat, delete, stop) plus the key; it never runs an
action itself.

**Parts.** `WindowApp` builds four objects and hands them to the QML as
`theme`, `translator`, `history` and `backend`. The QML holds layout and key
handling; every decision is in C++, where it is tested without a screen.

**Nothing blocks the window.** The keyring (`secret-tool` may wait 15 seconds
for an unlock prompt), Gemini (30 seconds) and a history folder full of files
are reached through `Background`: the work runs on a pool thread and touches
only what it was given by value; the result comes back to the window's thread,
and only while the object that asked still exists. What may wait for
something outside (the keyring, Gemini) has threads of its own (`runSlow()`),
so a keyring that waits to be unlocked never holds back the list or a copy.
F5 never starts a second lookup while one waits; a save or a test of the key,
one at a time, asks the keyring itself. `WindowServices` is the
seam: every call makes what it needs on the thread it runs on, so no object is
shared between threads, and tests replace the lot and run the work inline.
Closing the window cancels a request that is on its way.

**The list.** `HistoryModel` watches the folder. A change costs one file, not
the folder: `scanHistory()` lists the names (they sort by creation time),
keeps the newest `history_limit`, and reads only files whose size or
modification time changed. Rows are inserted, removed and updated in place,
and the selection belongs to an operation rather than to a row. While a run is
listed as running, history is put right every five seconds, the way every
fixer command does when it starts, so a run that died does not stay "running".
"21:14" becomes "30 Nov" when the day changes; the day is checked (every
minute, at every look at the folder, when the window gets the focus) rather
than timed for midnight, because a timer does not count a night the machine
spent asleep.

**Plain text, always.** The window shows text Fixer did not write: selections,
model answers, window titles. Every text item is `Text.PlainText`
(`Mono.qml`, `TextPane.qml`), so a tag is letters on the screen; a test walks
the whole item tree and fails on any item that is not. As a second line, the
built-in window's QML engine has a network access manager that sends every
request nowhere.

**Looks.** One monospace font, a cell (`theme.cellWidth`, `theme.lineHeight`)
that everything is laid out in, frames with their titles on them, the keys on
the bottom line: a terminal program drawn with Qt Quick. No Qt Quick Controls
and no Material style, so nothing but `theme` decides a color. `Theme` reads
all of the theme's `colors.toml`, maps it to eleven roles, and moves a text
role toward the foreground until it reaches a WCAG contrast (4.5 for text, 3.5
for secondary text, 3 for colored words): Omarchy's White theme has a
secondary gray that is fine in a terminal and unreadable as text. A color set
in `window.json` is used as written.

**Keys.** The commands and their default keys are data in
`WindowConfig::commands()`; `window.json` replaces any of them; the QML binds
one `Shortcut` per command to `backend.keys`, and the help overlay and the
bottom line show the same data. In Qt two enabled shortcuts with the same key
cancel each other out, and a key that begins with another's ("G, C" beside
"G") is never reached, so `Backend::assignKeys()` gives a key only when
nothing is in its way: what the user set comes before the defaults, the first
of two commands the user gave one key keeps it, Esc and Ctrl+C are never given
to a command, and each key that was not given is a line among
`backend.problems`.
The modes do the rest: while the API key is typed every shortcut but Esc is
off, and while a question waits only y, n and Esc are on.

**What is wrong stays visible.** `backend.problems` are whole sentences under
the status line for as long as they hold: a mistake in `window.json`, a key
that was not given, a color the theme does not have, a catalog that cannot be
read, the user's own QML that did not load, and why the key could not be read
or failed its test (the status line itself has room for a word about it).
They take the lines the window can spare, and one at the least; in a window
too small for more, the list gives way and then goes, and the result keeps
its title and three lines. What is not shown is counted: "and 2 more", or
"1/3" in front of the one line there is room for.

**Answers are tied to what was asked.** The delete question remembers the
operation it is about, and `Backend::remove(id)` deletes that one or nothing;
the question ends when another operation is selected. "Again" selects the
entry whose `retryOf` names the repeated operation, not whatever arrives
next, and stops waiting after fifteen seconds. Every look at the key has a
serial number, and only the newest one's answer is used, so a lookup that was
waiting for the keyring to be unlocked cannot overwrite what a later save
found out. What the last test of the key found is remembered with a
fingerprint of that key (never the key): looking the key up again, as F5
does, shows the same result for as long as the key is the same one.

**The user's own QML.** `fixer open --eject` copies the built-in QML to
`~/.config/fixer/window/`; when `Main.qml` is there, it is loaded instead of
the built-in one, and when it does not load, the built-in one opens and says
so. This is the last step of "everything is a file": settings for looks and
keys, catalogs for words, and the layout itself for the rest. The four context
objects are the interface such a copy is written against.

**Starting it.** `fixer open` looks for the program beside itself (a build
tree) and in the folder the build recorded (`../lib/fixer` in a package),
focuses a window that is already open (`hyprctl clients -j`, class `fixer`,
then `hl.dsp.focus`, as Omarchy's own launch-or-focus does) and otherwise
`execv`s the program, so the launcher sees one process. `FIXER_WINDOW` names
another program, and a name that leads nowhere means "no window": that is how
the tests switch it off.

## Tests

- `tests/<module>_tests.cpp`: QtTest, one program per file, ending with
  `QTEST_GUILESS_MAIN(Class)` and `#include "<file>.moc"`. They use the
  stand-ins in `tests/fakes.h` (`FakeClock`, `FakeDesktop`, `FakeModelClient`,
  `FakeSecretStore`, `FakeNotifier`, `FakeRunLock`, `FakeProcessRunner`,
  `ScriptedHistoryStore`, `TempHome`) and never touch the real home folder,
  the real clipboard or the network. Avoid raw string literals that contain
  an odd number of double quotes in a test file: Qt's moc then loses the test
  class and the link fails with a missing vtable.
- `tests/test_*.py`: Python `unittest`, standard library only, against the
  built binary with stand-ins for `hyprctl`, `wl-copy`, `wl-paste`,
  `secret-tool` and `omarchy-notification-send` on `PATH`, and a local HTTP
  server in place of Gemini (`FIXER_GEMINI_BASE_URL`, honoured only for this
  machine).
- `tests/window/*_tests.cpp`: the window, offscreen (`QTEST_MAIN`, software
  rendering). The parts are tested one by one with `Background` running inline,
  then the real QML is loaded and driven with key events. One test walks every
  item and insists on plain text; one collects every word the window can say
  (`qsTr` in the QML, `QT_TR_NOOP` in the backend, the command list) and
  expects each in both catalogs; any QML warning fails the test it came from.
- `bin/test` builds and runs all of them. They need no display and no network.
- To see the window without a desktop: `fixer open --demo --grab shot.png`
  renders it on made-up operations and saves a picture. `--row` and `--show`
  choose what the picture shows; `FIXER_OMARCHY_CURRENT=<folder>` reads the
  theme from `<folder>/theme/colors.toml` instead of the real one.

## Where this differs from the Omarchy app template, and why

- Two programs instead of one, and `QCoreApplication` for the commands: no
  command draws anything, and the GUI libraries cost start-up time on every
  hotkey press (see "Shape").
- CMake instead of qmake: one build for two programs and twenty test
  programs. `bin/build`, `bin/test` and `bin/install` do what the template's
  scripts do.
- No Material style. The template sets an accent on a fixed dark window; this
  window takes every color from the theme, light themes included, and draws
  its own few controls.
- `Localizer` for the notifications, without `QGuiApplication`; the window
  uses the template's `Translator`, changed only to read the language the way
  `Localizer` does and to read the user's catalogs too.
- The icon is the template's: a rounded square in Omarchy's default accent
  with the app's mark on it. It is the one thing that does not follow the
  theme, as with Omarchy's own apps.
- One test program per file instead of one for the whole app, so modules are
  tested apart.
- CI installs its dependencies from a list in the workflow, because the
  package is not in omarchy-pkgs.

## Where this differs from the spec, and why

The specification (in Russian, not part of this repository) was written
before the code. Four things were decided differently while building it:

- **Two programs, not one binary.** The spec says one binary; the window is
  `fixer-window`, which `fixer open` turns into. Measured on the target
  machine, Qt Quick linked into `fixer` made every start, and so every hotkey
  press, 8 to 10 ms slower. The user still types one command and installs one
  package.
- **The key is typed on the bottom line.** The spec puts an input field into
  the status line when there is no key. A terminal program asks on its bottom
  line; the status line says "no Gemini key — press a".
- **More files than the spec lists.** `window.json`, `i18n/` and `window/`
  came with the requirement that everything can be changed in a file, and
  `fixer config` with them. `config.json` gained comments.
- **Not in the AUR yet.** The spec's last stage ends with a published
  package. The recipe builds and installs from a checkout (`bin/install`);
  publishing needs the repository to be public first.

## Open risks

- **Layout after a synthetic key.** By the Hyprland 0.56.2 source, the
  application is told the first layout is active after each synthetic key, so
  with a second layout active the next typed letters may be wrong until a
  modifier key is pressed. Not confirmed by hand yet; no workaround is built.
- **Hyprland's legacy configuration.** Keys go through the Lua dispatcher API
  (`hl.dsp.send_key_state`). A Hyprland that runs the old hyprlang
  configuration is not supported yet; `fixer doctor` says so.
- **Minimum Hyprland version** is not established; 0.56.2 is the tested one.
- **English inside translated notifications.** A mistake in an action file or
  in `config.json` is reported with the sentence the commands print
  (`fix-grammar.txt, line 2: …`), in English also when the notifications are
  Russian. Text that came from Hyprland, a tool or Gemini is shown as it came,
  and so is the technical cause in parentheses after "Done — paste with
  Super+V…" (for example `hyprctl did not answer`).
- **An unconfirmed key** (hyprctl gave no answer in time) cannot be told from
  a key that was pressed. Fixer releases the key and says what it does not
  know; it has not been seen on a real desktop.
- **The window on a real desktop.** It is tested offscreen, with synthetic
  keys. Not yet seen by a person on Hyprland: how fast it opens, the theme and
  language switches as they really happen, and its keys while a second
  keyboard layout is active (Qt maps a shortcut's letter to the key that
  types it in a Latin layout; that is Qt's behaviour, not something this code
  does).
- **English in the window's second line.** A mistake in `window.json` is
  reported with the sentence the commands print, in English.
