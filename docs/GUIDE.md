# Fixer for Hyprland: the guide

Everything about Fixer in one place. The short version is the
[README](../README.md).

Select text in any window, press a hotkey, and the selection is replaced by
Google Gemini's rewrite of it: corrected grammar, a translation, a shorter
version, whatever the action's prompt asks for. Fixer is a small command-line
tool, not a background service. The hotkey starts `fixer run <action>`, which
copies the selection, sends it to Gemini with your own API key, pastes the
answer back into the same window and exits.

![The Fixer window: the list of operations on the left, the source and the result of the selected one on the right, the keys on the bottom line](window.png)

`fixer open` shows what Fixer did: every operation with its source and its
result, so a result that was not pasted is never lost. It looks like a
terminal program and follows the Omarchy theme. And like a terminal program
it is all files: every setting, color, key and word, and the window's layout
itself, can be changed in a file under `~/.config/fixer`
([Settings](#settings-everything-is-a-file)).

## Status

Version 0.1.0, the first one. It has everything the first version was meant
to have: running actions from a hotkey, action files, the API key, history,
retry, notifications, the window (`fixer open`), `fixer doctor`, `fixer binds`,
`fixer config` and an Arch package. It is built and tested on Omarchy 4.5
with Hyprland 0.56.2; the window's tests drive it without a desktop.

## Supported environments

| Environment | Supported | What to expect |
| --- | --- | --- |
| Omarchy 4.5 or newer | Yes | The main target. Notifications have buttons (Cancel, Retry, Open) and follow Omarchy's language. |
| Hyprland with the Lua configuration, without Omarchy | Yes | Notifications go through `notify-send`, without buttons. |
| Hyprland with the legacy (hyprlang) configuration | Not yet | Keys go through Hyprland's Lua dispatcher API, which the legacy configuration does not have. `fixer doctor` reports that the session runs the legacy configuration, which Fixer does not support yet. |
| GNOME, KDE, Sway, X11 | No | Fixer stops before touching anything and says `Fixer works only on Hyprland. This session is "<desktop>".` `fixer doctor` says the same. |

Adding another desktop is described in [CONTRIBUTING.md](../CONTRIBUTING.md).

## Requirements

- Hyprland, running the Lua configuration (Omarchy 4 and newer does).
- wl-clipboard 2.2 or newer (`wl-copy`, `wl-paste`). Older versions lack
  `--sensitive`, which keeps Fixer's clipboard entries out of clipboard
  managers.
- An API key store: libsecret's `secret-tool` with a running Secret Service
  keyring (on Omarchy, GNOME Keyring), or the `GEMINI_API_KEY` environment
  variable. When the variable is set, it is used instead of the keyring, and
  `fixer doctor` says where the key comes from.
- Qt 6 base (Core and Network) and libxkbcommon. The window also needs Qt 6
  declarative (Qt Quick) and Qt 6 Wayland.
- A Gemini API key.
- Optional: `omarchy-notification-send` (on Omarchy) or `notify-send` for
  notifications. Without either, runs work silently.

To build: CMake 3.21 or newer, a C++20 compiler and pkg-config. On Arch (on
Omarchy only `cmake` is missing):

```bash
sudo pacman -S --needed base-devel cmake qt6-base qt6-declarative qt6-wayland libxkbcommon wl-clipboard libsecret
```

## Install

On Arch and Omarchy, as a package. In the source folder:

```bash
bin/install
```

This builds the package with `makepkg` and installs it, asking for the
administrator's password. It puts `fixer` in `/usr/bin`, the window program in
`/usr/lib/fixer`, and Fixer in the app launcher. `sudo pacman -R fixer`
removes it again. The package is not in the AUR yet.

Anywhere else, or without a package:

```bash
bin/build
cmake --install build --prefix ~/.local
```

This installs `~/.local/bin/fixer`, the window program under
`~/.local/libexec/fixer/`, the launcher entry and the icon under
`~/.local/share/`. The hotkeys run `fixer` by name, so `~/.local/bin` must be
on the `PATH` that Hyprland starts programs with; if a hotkey does nothing,
write the full path of the binary in its bind line.

`cmake -DFIXER_WINDOW=OFF` builds the commands without the window, and then
needs neither Qt Quick nor a display.

## First run

1. Run `fixer doctor`. It checks the session, Hyprland and its configuration,
   wl-clipboard, the key codes, the keyring, the API key, `config.json`, the
   actions and the notification program, and its last line says what to do
   next. It changes nothing.
2. Run `fixer key set` and paste your Gemini API key. It is read without echo
   (or from stdin when stdin is not a terminal) and stored in the keyring;
   never pass it as an argument. `fixer key check` tests it against Gemini.
   Or do both in the window: open Fixer from the app launcher (or run
   `fixer open`), press `a`, paste the key and press Enter.
3. Run `fixer actions`. On the first run this creates
   `~/.config/fixer/actions/fix-grammar.txt` and lists it. `fixer actions
   starter` adds nine more.
4. Run `fixer binds`. It prints one line per enabled action and one for
   `fixer cancel`, each with `<KEY>` where your key goes. On Omarchy, paste
   them into `~/.config/hypr/bindings.lua`; on Hyprland without Omarchy, into
   your `hyprland.lua`. Replace each `<KEY>`, then run `hyprctl reload` and
   `hyprctl configerrors`. On Omarchy, `omarchy menu keybindings --print`
   shows the combinations already taken; Alt+Space, the right Alt and
   Ctrl+Alt+Space belong to dictation. Fixer never edits your configuration
   itself. On Omarchy the lines look like this:

   ```lua
   o.bind("SUPER + ALT + G", "Fixer: Fix grammar", "fixer run fix-grammar")
   o.bind("SUPER + ALT + Z", "Fixer: cancel", "fixer cancel")
   ```

5. Select some text in a browser or mail window and press the hotkey. The
   first run shows a one-time note that the selected text is sent to Google
   Gemini with your own key.

## Actions

An action is a text file in `~/.config/fixer/actions/`. The file name without
`.txt` is the action's name on the command line: `fixer run fix-grammar` runs
`fix-grammar.txt`. Names use Latin letters, digits and dashes. The file is
read at every run, so an edit takes effect at the next press.

```text
---
name: Fix grammar
model: models/gemini-3.6-flash
output: replace
enabled: true
---
Fix grammar and make it sound simple and natural: {text}. Return only the corrected text.
```

The header between the two `---` lines is optional; a file without one is all
prompt. Header lines are `key: value`.

| Field | Values | When left out |
| --- | --- | --- |
| `name` | Any text; shown in notifications and history | The file name |
| `model` | A Gemini model id, such as `models/gemini-3.6-flash` | `default_model` from the settings |
| `output` | `replace` or `append` | `replace` |
| `enabled` | `true` or `false`; a disabled action does not run and gets no bind line | `true` |
| `id` | A UUID, used only for exchange with Fixer for Mac | None |

Unknown keys are kept when Fixer rewrites the file and are otherwise ignored.
A mistake in the header (a bad value, a line without a colon, a header that
never ends) stops the run before anything is sent, and the message names the
file and the line, for example `fix-grammar.txt, line 3: output must be
replace or append.` `fixer actions` lists every file that does not parse.

**`{text}`** in the prompt is replaced by the selection. An action with
`{text}` needs a selection: with nothing selected it stops and sends nothing.
A prompt without `{text}` is sent as it is, and the selection is not added to
it. (Fixer for Mac appends the selection to such prompts; this version
deliberately does not.) `{voice}` is not supported: an action that uses it
does not run.

**`replace`** puts the answer in place of the selection. **`append`** keeps
the selection and adds the answer after it: the selection, a line break, the
answer. An `append` action reads the selection even when its prompt has no
`{text}`; with nothing selected it delivers just the answer.

`fixer actions new <name>` creates `<name>.txt` from a template.
`fixer actions starter` adds the starter actions: Fix grammar, Translate →
English, Summarize, Professional tone, Explain simply, Shorten, Bullet points,
Reply draft, Make friendly and Key takeaways. They follow the default model.

## The window

`fixer open`, or Fixer in the app launcher, opens the window. With a window
already open it brings that one forward instead of opening a second.

- On the left, the operations in history, newest first: when, which action,
  how it ended (`pasted`, `on clipboard`, `failed`, `running`…) and the first
  line of the source. The list follows the history folder by itself, so a run
  shows up while it is still running.
- On the right, the source and the result of the selected operation, and the
  error when there was one.
- On the top line, what Fixer needs to work: where the Gemini key comes from
  and how many actions there are.
- On the bottom line, the keys.

| Key | What it does |
| --- | --- |
| `j` / `k`, arrows | Next and previous operation |
| `g` / `G`, Home / End | Newest and oldest operation |
| `c`, `s` | Copy the result, copy the source |
| `Ctrl+C` | Copy the text selected with the mouse |
| `r` | Run the operation again from its stored source; the result goes to the clipboard and is never pasted |
| `d`, Delete | Delete the operation, after asking: `y` deletes it, `n` or Esc keeps it |
| `x` | Stop the action that is running |
| `Tab`, PgUp / PgDn, `Ctrl+U` / `Ctrl+D` | Choose the pane that scrolls, and scroll it |
| `a`, `t` | Enter the Gemini API key (shown as stars, stored in the keyring, tested at once); test the key |
| `o`, `e` | Open the actions folder, open the settings folder |
| `F5` | Read history and settings again |
| `?`, `q`, Esc | Show the keys, close the window, leave a prompt |

Everything is also a click: the list, the keys on the bottom line, the key
and the actions on the top line. Whatever is wrong and stays wrong is said in
whole sentences under the top line: a mistake in `window.json`, a catalog
that cannot be read, a key that failed its test.

The window follows Omarchy while it is open: the theme's colors, the text
size of the shell, the language, and Hyprland's window rounding. Outside
Omarchy it uses a built-in dark or light palette, whichever the system asks
for. Whatever an operation holds is shown as plain text: a tag in a model's
answer is letters on the screen, and nothing in it is rendered, fetched or
run.

It is an ordinary window with the class `fixer`. To have it float, add a rule
to your Hyprland configuration; on Omarchy:

```lua
o.window("^fixer$", { float = true, center = true, size = { 1100, 700 } })
```

## Commands

Every command exits with 0 or 1, writes errors as one English sentence to
stderr, and with `--json` prints one JSON object. Output is in English. Only
`fixer open` needs a display.

| Command | What it does |
| --- | --- |
| `fixer run <action> [--json] [--quiet]` | Runs an action on the selection of the focused window. This is what the hotkeys call. `--quiet` shows no notifications. Exits 0 when the result was pasted or left on the clipboard. |
| `fixer cancel` | Stops the run in progress; nothing is pasted. Exits 1 with `Nothing is running.` when there is none. |
| `fixer last [--copy] [--json]` | Prints the latest result; `--copy` puts it on the clipboard instead. |
| `fixer retry [<id>] [--json]` | Repeats a stored operation, the latest one or the one with this id (a unique prefix is enough), from its saved source text. The result goes to the clipboard and is never pasted. |
| `fixer actions [--json]` | Lists the actions and the problems in their files. |
| `fixer actions new <name>` | Creates a new action file from a template. |
| `fixer actions import <file> [--update]` | Imports actions exported from Fixer for Mac. |
| `fixer actions export [<file>]` | Writes the actions as the JSON Fixer for Mac uses. |
| `fixer actions starter` | Adds the starter actions. |
| `fixer key set` | Stores the Gemini API key in the keyring, read without echo or from stdin. |
| `fixer key check` | Checks the key by asking Gemini for its list of models. |
| `fixer key clear` | Removes the key from the keyring. |
| `fixer binds [--json]` | Prints ready-to-paste hotkey lines for Omarchy or plain Hyprland. |
| `fixer doctor [--json]` | Checks everything Fixer needs and says what is missing. Read-only. |
| `fixer history [--json] [--limit <n>]` | Lists stored operations, newest first. |
| `fixer history clear` | Deletes every finished history entry. |
| `fixer open` | Opens the window, or brings the open one forward. `--builtin`, `--eject`, `--demo`, `--grab <file.png>` and `--size <WxH>` are described by `fixer open --help`. |
| `fixer config [--json]` | Shows every file Fixer reads and every setting in effect, marking the ones that differ from their default. Read-only. |
| `fixer config init` | Writes `config.json` and `window.json` with every setting commented out and explained. Never replaces a file that is there. |
| `fixer help [<command>]` | Shows the commands. |

`fixer run`, `fixer actions` and `fixer binds` create the first action when
the actions folder is missing or empty. `fixer actions import` does not, so
actions imported from the Mac keep their own file names, and outside Hyprland
`fixer run` creates nothing at all. `fixer last` and `fixer history` first
mark runs whose process died as `interrupted` and delete expired entries.

## Settings: everything is a file

Fixer has no settings screen. What it does, how its window looks, which keys
drive it and every word it says are files under `~/.config/fixer` (or
`$XDG_CONFIG_HOME/fixer`). Every one is optional: without it the default
applies, and deleting it brings the default back.

| File | What it sets |
| --- | --- |
| `config.json` | How a run behaves |
| `window.json` | How the window looks, and its keys |
| `actions/<name>.txt` | The actions ([Actions](#actions)) |
| `i18n/<language>.json` | Your own wording and translations |
| `window/*.qml` | Your own copy of the window itself |

`fixer config` lists all of them with every setting in effect.
`fixer doctor` checks the two settings files, the actions and your catalogs.
`fixer config init` writes `config.json` and `window.json` with every setting
listed, explained and commented out. Each setting is one line, so removing
the two slashes in front of a line changes exactly that setting.

Both files are JSON that may carry comments (`//` and `/* */`) and a comma
after the last entry:

```jsonc
{
    // a week of history is enough
    "retention_days": 7,
}
```

A value of the wrong type or out of range is an error that names the key; a
file that is not valid JSON is an error that names the line. A hotkey's
notification, `fixer config` and `fixer doctor` all say it the same way, and
so does the window. A file with nothing in it is such an error too: only
`{}`, or no file at all, means "the defaults".
Unknown keys are not errors; `fixer doctor`, `fixer config` and the window
list them.

Deleting old history is the one thing a wrong setting cannot take back, so
Fixer deletes by age only when it knows how long you want history kept. A
key that reads like `retention_days` misspelt (`retention_day`,
`retentionDays`, `history_days`) is still only an unknown key, but while it
is there nothing is deleted from history, and `fixer doctor`, `fixer config`
and the window say so.

### config.json: how a run behaves

Read at every run.

| Key | Default | Meaning |
| --- | --- | --- |
| `default_model` | `"models/gemini-3.6-flash"` | The model for actions that name none. |
| `retention_days` | `30` | How long finished history entries are kept: `0`, `7`, `30` or `90`; `0` keeps them forever. |
| `verify_selection` | `true` | Before pasting, copy again and paste only if the same text is still selected. |
| `paste_in_terminals` | `false` | Paste into terminals too (with Ctrl+Shift+V). Off by default, because a multi-line answer on a command line is dangerous. |
| `terminal_classes` | A list of common terminals (Alacritty, kitty, foot, Ghostty, WezTerm, Konsole, GNOME Terminal, and others) | Window classes treated as terminals. On Omarchy the `terminal` window tag is used as well. |
| `strict_selection` | `false` | Accept a copy only when it equals the primary selection. For editors that copy the whole line when nothing is selected. |
| `keep_result_in_clipboard` | `false` | After a paste, leave the result on the clipboard (as an ordinary entry) instead of putting the previous content back. |
| `paste_settle_ms` | `500` | Milliseconds to wait after Paste before the previous clipboard goes back; `0` to `5000`. Raise it if a slow application pastes the old clipboard. |
| `max_input_chars` | `20000` | The longest selection sent, in characters; `1` to `1000000`. A longer one is refused before anything is sent. |
| `capture_timeout_ms` | `400` | How long to wait for the window to answer Copy, in milliseconds; `50` to `5000`. |
| `copy_key` | `"auto"` | The key sent with Ctrl for Copy: `"auto"` finds the key that types `c` in your first Latin layout, or `"code:<number>"` names a key code, such as `"code:54"`. |
| `paste_key` | `"auto"` | The same for Paste and `v`, such as `"code:55"`. |

### window.json: how the window looks, and its keys

The window reads this file again whenever it changes, so an edit shows at
once. A mistake in it never stops a run: the window says what is wrong on its
second line and uses the defaults meanwhile.

| Key | Default | Meaning |
| --- | --- | --- |
| `font_family` | `"auto"` | The font. `"auto"` is the system's monospace font, the one the terminal uses. |
| `font_size` | `"auto"` | The text size in pixels, `6` to `72`. `"auto"` is the text size of the Omarchy shell. |
| `radius` | `"auto"` | How round the corners of the panes are, `0` to `40`. `"auto"` follows Hyprland's windows. |
| `border_width` | `1` | The width of the frames, `0` to `6`. |
| `list_width` | `46` | The width of the list in characters, `24` to `160`. |
| `history_limit` | `1000` | How many of the newest operations the list holds, `10` to `100000`. |
| `time_format`, `date_format` | `"HH:mm"`, `"d MMM"` | How today's and older operations are dated in the list, as Qt date formats. |
| `detail_format` | `"d MMMM yyyy, HH:mm:ss"` | How the time of the selected operation is written in full. |
| `color_<role>` | `"auto"` | A color: `"#rrggbb"`, or the name of a color in the Omarchy theme's `colors.toml` such as `"accent"`, which then follows the theme. The roles are `background`, `foreground`, `bright`, `dim`, `accent`, `border`, `selection`, `selection_text`, `ok`, `warning` and `error`. |
| `key_<command>` | See [The window](#the-window) | The keys of a command, as a list of Qt key sequences: `["J", "Down"]`, `["Ctrl+D"]`, `["Shift+G"]`. An empty list leaves the command without a key. `fixer config` lists the commands. Esc, `Ctrl+C` and the `y` and `n` of a question are not settings. |

```jsonc
{
    "font_size": 15,
    "color_accent": "#ff8800",
    "color_dim": "muted",          // the theme's own "muted", whatever the theme
    "key_next": ["N", "Down"],
    "key_quit": ["Q", "Ctrl+W"],
}
```

With `"auto"` colors the window takes the theme's and makes sure every one of
them can be read: a theme's secondary gray that is too pale for text is
darkened just enough. A color you set yourself is used exactly as written.

No key ever belongs to two commands, because such a key would do nothing.
A key you give to a command is that command's, also when another command had
it by default; of two commands you gave the same key, the first keeps it. The
window says in a line of its own what it did not give, and
`"key_<command>": []` is how to say that a command needs no key.

### i18n: your own words

Fixer speaks English and Russian and follows Omarchy's language (or the
system's). The words of the notifications and of the window can be replaced,
and any language added, with a catalog in `~/.config/fixer/i18n/`: a JSON
object from the English text to yours, in a file named after the language
exactly as Omarchy writes it (`ru.json`, `pt-BR.json`).

```json
{
    "No text selected": "Select something first",
    "history": "log"
}
```

`en.json` rewords the English; `de.json` adds German. The built-in catalogs,
[src/i18n/en.json](../src/i18n/en.json) and [src/i18n/ru.json](../src/i18n/ru.json),
list the texts there are. Like the settings files, a catalog may carry
comments and trailing commas. The window picks a changed catalog up at once.
A catalog that cannot be used (not valid JSON, not named after a language)
changes nothing, and `fixer doctor`, `fixer config` and the window say which
one and why.

Three kinds of text stay as they are: command output, which is English
whatever the catalogs say so that scripts keep working; a mistake in one of
your own files (the settings, an action, a catalog, your own copy of the
window), which is reported with the sentence the commands print; and text
that came from Hyprland, a tool or Gemini.

### window: your own copy of the window

The window is a handful of QML files. For anything the settings above do not
reach:

```bash
fixer open --eject
```

copies them to `~/.config/fixer/window/`, and from then on `fixer open` shows
that copy. It is yours to change in any way: the layout, what a row shows, new
keys. `fixer open --builtin` shows the original, and deleting the folder goes
back to it for good. If your copy does not load, the built-in window opens
and says so.

A new version of Fixer never touches your copy. To see what changed in the
original, write a fresh copy somewhere else and compare:

```bash
fixer open --eject --to /tmp/fixer-window
diff -ru ~/.config/fixer/window /tmp/fixer-window
```

`fixer open --eject --force` replaces the files in `~/.config/fixer/window`
with the originals; your changes to them are lost.

## What happens to your text

- The selected text and the action's prompt are sent to Google Gemini
  (`generativelanguage.googleapis.com`) over HTTPS with your own API key.
  Fixer contacts nothing else and has no telemetry. What Google does with the
  text depends on the terms of your key's plan; check them before you use
  Fixer on confidential mail.
- Notifications show the action's name and the state of the run, never your
  text or the answer.
- The API key lives in the system keyring (or in `GEMINI_API_KEY` if you set
  it). It never appears in a file Fixer writes, a log, history or a command
  line.
- History is stored locally and unencrypted, one JSON file per operation in
  `~/.local/state/fixer/history/`, with mode 0600 in a 0700 folder. An entry
  holds the source text, the prompt, the result, any error, and the class and
  title of the window. Finished entries older than 30 days (see
  `retention_days`) are deleted the next time Fixer runs an action, lists
  its history or opens its window. Nothing runs in the background, so
  nothing is deleted while Fixer is not used, and a file Fixer cannot read
  is left where it is. Nothing is deleted either while `config.json` cannot
  be read or leaves the retention in doubt
  ([Settings](#settings-everything-is-a-file)).
  `fixer history clear` deletes every finished entry at once.
- If Hyprland does not confirm a Paste in time, Fixer cannot know whether
  the text reached the window. It leaves the result on the clipboard and asks
  you to look at the window before pasting again.
- The clipboard is restored after a paste. What Fixer itself puts on the
  clipboard in the meantime (a one-time marker, the result while it is being
  pasted, the restored content) is marked sensitive, so clipboard managers
  skip it. A result left for you to paste by hand is an ordinary entry.
- The selection itself is copied by the application when Fixer presses Copy,
  so Fixer cannot mark it: a clipboard manager may record the selected text.
- `FIXER_DEBUG=1` prints step timings and character counts to stderr, never
  text.

## How it works and its limits

Fixer reads the selection by a confirmed copy: it puts a one-time marker on
the clipboard, presses Ctrl+C in the window that had the focus (only if that
window is still active), and accepts only what the window puts on the
clipboard in answer. Before pasting it does the same again and pastes only if
the window is the same and the same text is still selected; otherwise the
result is left on the clipboard and a notification says to paste it with
Super+V.

- It works per window and per text, not per place. Identical text selected
  elsewhere in the same window (another tab, a second occurrence of the same
  line) is taken for the original, and the paste lands there. In Chromium and
  Thunderbird a paste is undone with one Ctrl+Z.
- Fixer never changes the focus and never activates a window.
- No automatic paste into terminals: the result stays on the clipboard
  (unless `paste_in_terminals` is on).
- Pasted text is plain. Formatting of the replaced text (bold, links) is lost.
- If another program writes to the clipboard during the copy, Fixer takes its
  text for the selection. The source text is always visible in history.
- A slow application may not have taken the result before the previous
  clipboard goes back. The result is in history: `fixer last --copy`.
- Known open issue: after a synthetic key, Hyprland may report the first
  keyboard layout (and Caps Lock and Num Lock off) to the application until a
  modifier key is pressed or the focus changes. With a second layout active,
  the next letters you type may come out in the first layout. No workaround is
  built yet.

## Coming from Fixer for Mac

On the Mac, export the actions of Fixer for Mac (checked with version 0.4.1):

```bash
defaults export com.geminimacros.GeminiMacros - | plutil -extract savedActions raw -o - - | base64 -d > fixer-actions.json
```

Copy the file to Linux and import it:

```bash
fixer actions import fixer-actions.json
```

- Every text action becomes a file. The id, name, prompt, model, output mode
  and enabled flag carry over.
- Shortcuts do not: bind keys with `fixer binds`.
- The built-in Dictation action is skipped.
- Actions whose prompt uses `{voice}` are imported switched off.
- Actions without `{text}` are imported as they are and listed in the report,
  because they behave differently here: the selection is not appended to
  their prompt.
- Importing again leaves actions with the same id alone; `--update` replaces
  them.
- History is not carried over.

`fixer actions export fixer-actions.json` writes the same JSON with the same
field names. Fixer for Mac cannot import it yet.

## Remove everything

```bash
fixer key clear
sudo pacman -R fixer
rm -r ~/.config/fixer ~/.local/state/fixer ~/.cache/fixer
```

Run `fixer key clear` first, while the binary is still there. After
`cmake --install build --prefix ~/.local` there is no package to remove;
delete the files instead:

```bash
rm ~/.local/bin/fixer ~/.local/share/applications/fixer.desktop
rm ~/.local/share/icons/hicolor/scalable/apps/fixer.svg
rm -r ~/.local/libexec/fixer ~/.local/share/licenses/fixer
```

Then delete the Fixer lines from `~/.config/hypr/bindings.lua` (or your
`hyprland.lua`) and run `hyprctl reload`. Removing the package leaves only
what is yours behind: your settings and actions in `~/.config/fixer`, your
history in `~/.local/state/fixer`, and `~/.cache/fixer`, where Qt keeps the
window's compiled layout.

## Development

```bash
bin/build     # build into build/
bin/test      # build, then run every test with ctest; arguments go to ctest
bin/install   # build the Arch package and install it
```

How the code is organised, and the rules for it, are in
[docs/ARCHITECTURE.md](ARCHITECTURE.md). The tests need no display and no
network; the window's tests drive the real QML offscreen. To look at the
window without a desktop, or without your own history in it:

```bash
build/fixer open --demo                  # made-up operations; reads and writes nothing of yours
build/fixer open --demo --grab shot.png  # the same as a picture, no display needed
```

See [CONTRIBUTING.md](../CONTRIBUTING.md).

## License

MIT. See [LICENSE](../LICENSE).
