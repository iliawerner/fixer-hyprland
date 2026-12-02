# Fixer for Hyprland

English · [Русский](README.ru.md)

Select text in any window, press a hotkey, and the selection is replaced by
Google Gemini's answer: corrected grammar, a translation, a summary, whatever
the action's prompt asks for.

Fixer is a small command-line program, not a background service. The hotkey
starts `fixer run <action>`: it copies the selection, sends it to Gemini with
your own API key, pastes the answer into the same window and exits.

![The Fixer window: the list of operations on the left, the source and the result of the selected one on the right, the keys at the bottom](docs/window.png)

This is a port of [Fixer for Mac](https://github.com/iliawerner/Fixer-app) to
Omarchy and Hyprland. Version 0.1.0, the first one.

## What it does

- **Actions are text files.** One file in `~/.config/fixer/actions/` is one
  action: a prompt with `{text}` where the selection goes and, if you like, a
  model. Ten ready-made ones are included.
- **Nothing is lost.** Every operation is kept in history with its source and
  its result. If the paste did not happen, the result stays on the
  clipboard: paste it yourself (Super+V on Omarchy).
- **A window that looks like a terminal.** `fixer open` shows the history, is
  driven from the keyboard and takes its colors, font and language from
  Omarchy.
- **Everything is set in files.** The behavior, the colors, the window's
  keys, every word of the interface and the window's layout itself are files
  in `~/.config/fixer`.
- **Your own key, nobody in between.** The text goes to Google Gemini only.
  There is no telemetry.

## Requirements

- Hyprland with the Lua configuration. The main target is Omarchy 4.5 and
  newer; built and tested on Omarchy 4.5 with Hyprland 0.56.2.
- wl-clipboard 2.2 or newer.
- A keyring (GNOME Keyring on Omarchy) or the `GEMINI_API_KEY` variable.
- A Gemini API key; [Google AI Studio](https://aistudio.google.com/apikey)
  issues one.

GNOME, KDE, Sway and X11 are not supported: there Fixer stops without
touching anything. Hyprland's legacy configuration format (hyprlang) is not
supported yet either.

## Install

On Arch and Omarchy:

```bash
sudo pacman -S --needed base-devel cmake qt6-base qt6-declarative qt6-wayland libxkbcommon wl-clipboard libsecret
git clone https://github.com/iliawerner/fixer-hyprland.git
cd fixer-hyprland
bin/install
```

`bin/install` builds the package with `makepkg` and installs it.
`sudo pacman -R fixer` removes it. The package is not in the AUR yet.

Or without building: download the package from
[Releases](https://github.com/iliawerner/fixer-hyprland/releases) and
install it with `sudo pacman -U fixer-*.pkg.tar.zst`.

## First run

1. `fixer doctor` checks everything Fixer needs and says what is missing. It
   changes nothing.
2. `fixer key set` asks for the API key and stores it in the keyring; the key
   is never passed as an argument. `fixer key check` tests it.
3. `fixer actions starter` adds the ready-made actions.
4. `fixer binds` prints the lines for the hotkeys. Paste them into
   `~/.config/hypr/bindings.lua` (on Hyprland without Omarchy, into your
   `hyprland.lua`), replace `<KEY>` with a free key and run `hyprctl reload`:

   ```lua
   o.bind("SUPER + ALT + G", "Fixer: Fix grammar", "fixer run fix-grammar")
   o.bind("SUPER + ALT + Z", "Fixer: cancel", "fixer cancel")
   ```

   Fixer never edits your configuration itself.
5. Select text in a browser or a mail window and press the key.

## Actions

```text
---
name: Fix grammar
model: models/gemini-3.6-flash
output: replace
---
Fix grammar and make it sound simple and natural: {text}. Return only the corrected text.
```

The file name without `.txt` is the action's name on the command line; it may
hold Latin letters, digits and dashes. The header between the `---` lines is
optional. `output: replace` puts the answer in place of the selection,
`append` adds the answer after it. The file is read at every run, so an edit
takes effect at the next press.

## The window

`fixer open`, or Fixer in the app launcher.

| Key | What it does |
| --- | --- |
| `j` / `k`, arrows | Next and previous operation |
| `c`, `s` | Copy the result, copy the source |
| `r` | Run the operation again; the result goes to the clipboard |
| `d` | Delete the operation, after asking |
| `x` | Stop the action that is running |
| `a` | Enter the Gemini API key |
| `o`, `e` | Open the actions folder, the settings folder |
| `?`, `q` | Show all the keys, close the window |

The window follows Omarchy while it is open: a change of theme or language
shows at once.

<p>
  <img src="docs/window-light.png" width="49%" alt="The Fixer window in the light Catppuccin Latte theme">
  <img src="docs/window-ru.png" width="49%" alt="The Fixer window in the Gruvbox theme with the Russian interface">
</p>

## Settings are files

There is no settings screen. Every file is optional: without it the default
applies.

| File in `~/.config/fixer` | What it sets |
| --- | --- |
| `config.json` | How a run behaves: the model, how long history is kept, pasting |
| `window.json` | How the window looks, and its keys: font, colors, sizes |
| `actions/<name>.txt` | The actions |
| `i18n/<language>.json` | Your own wording and translations |
| `window/*.qml` | Your own copy of the window itself (`fixer open --eject`) |

`fixer config` shows every file and every setting in effect.
`fixer config init` writes both settings files with every setting explained
and commented out.

Every command, setting and limit is described in the
[guide](docs/GUIDE.md).

## What happens to your text

- The selected text and the prompt go to Google Gemini over HTTPS with your
  key. Fixer contacts nothing else. What Google does with the text depends on
  the terms of your key's plan: check them before you use Fixer on
  confidential mail.
- The key lives in the system keyring (or in `GEMINI_API_KEY` if it is set)
  and never appears in a file Fixer writes, in history or on a command line.
- History is stored locally and unencrypted in
  `~/.local/state/fixer/history/`. Finished entries older than 30 days are
  deleted; `retention_days` sets how long.
- Notifications show the action's name and its state, never the text.
- By default the result is not pasted into terminals: it stays on the
  clipboard. `paste_in_terminals` changes that.
- The selection is copied by the application itself, so a clipboard manager
  may record it.

## How it was made

The idea, the requirements and the decisions are mine, as with Fixer for
Mac. The architecture, the code, the tests and the documentation were
written from my specification by Claude (Anthropic) in Claude Code. The
project is built and tested on Omarchy; `bin/test` runs the automated tests.

## License

MIT, see [LICENSE](LICENSE).
