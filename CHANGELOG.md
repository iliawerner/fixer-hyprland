# Changelog

All notable changes to this project are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to
[Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## 0.1.0 — unreleased

The first version: the commands, the window and the package.

### Added

- `fixer run <action>`, started by a Hyprland hotkey: reads the selection of
  the focused window by a confirmed copy, sends it to Gemini and pastes the
  answer back into the same window, or leaves it on the clipboard when the
  window, the selection or a terminal rules out a paste. The previous
  clipboard is restored, and Fixer's own clipboard entries are marked
  sensitive. `fixer cancel` stops a run.
- Actions as text files in `~/.config/fixer/actions/`, with an optional
  header (`name`, `model`, `output`, `enabled`, `id`), `{text}` for the
  selection, and the output modes `replace` and `append`. `fixer actions`
  lists them and the problems in their files; `fixer actions new` creates one.
- Starter actions: a fresh install gets Fix grammar, and
  `fixer actions starter` adds the other nine from Fixer for Mac.
- Import from and export to Fixer for Mac's actions JSON:
  `fixer actions import [--update]` and `fixer actions export`.
- Google Gemini through the `generateContent` API, with the user's own key,
  a 30-second timeout and a one-time note that the selected text is sent to
  Google.
- The API key in the system keyring through `secret-tool`, or from
  `GEMINI_API_KEY`: `fixer key set`, `check` and `clear`.
- History: one JSON file per operation in `~/.local/state/fixer/history/`,
  written before the request and before the paste, kept for 30 days by
  default. `fixer last`, `fixer history`, `fixer history clear`, and
  `fixer retry`, which repeats an operation from its saved source text and
  leaves the result on the clipboard.
- Notifications through `omarchy-notification-send` with Cancel, Retry and
  Open buttons, or `notify-send` without buttons, in English or Russian. They
  never show the user's text.
- The window, `fixer open` and Fixer in the app launcher: the operations in
  history with the source and the result of the selected one, copy, run
  again, delete and stop from the keyboard, and the Gemini key entered and
  tested without a terminal. It looks like a terminal program, follows the
  Omarchy theme, text size, language and window rounding while it is open,
  and shows whatever an operation holds as plain text. With a window already
  open, `fixer open` brings that one forward.
- Everything is a file. `config.json` and the new `window.json` (font, sizes,
  every color, every key of the window) may carry comments and trailing
  commas; `fixer config` shows every file and setting in effect, and
  `fixer config init` writes both files with every setting explained and
  commented out, one line each. A syntax error in either is reported with
  its line, a wrong value with its key. Catalogs in `~/.config/fixer/i18n/`
  reword or translate the texts of the notifications and the window, and
  `fixer doctor` names a catalog that cannot be used. `fixer open --eject` copies the window's own QML to
  `~/.config/fixer/window/`, where it can be changed freely.
- History is deleted by age only when the retention is known beyond doubt:
  not while `config.json` cannot be read, has nothing in it, holds a key that
  reads like `retention_days` misspelt, or is in the middle of being saved.
  `fixer doctor`, `fixer config` and the window say when the file cannot be
  read or holds such a key.
- An Arch package built from the checkout by `bin/install`: `fixer`, the
  window program, the launcher entry and the icon.
- `fixer doctor`, which checks the session, Hyprland, wl-clipboard, the key
  codes, the keyring, the key, the settings, the actions and notifications,
  and says what to do next.
- `fixer binds`, which prints ready-to-paste hotkey lines for Omarchy or
  plain Hyprland.
- Settings in `~/.config/fixer/config.json`.

### Not yet

- The package in the AUR.
- Hyprland running the legacy (hyprlang) configuration.
