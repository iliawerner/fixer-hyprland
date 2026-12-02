# Contributing to Fixer for Hyprland

Thank you for helping. This file covers building and testing, the rules every
change follows, how to change the window, how to add support for another
desktop, how a release is made, and how to report a bug without sending anyone
your text.

## Build and test

You need CMake 3.21 or newer, a C++20 compiler, pkg-config, Qt 6 base (Core,
Network and Test), Qt 6 declarative (Qt Quick) for the window, libxkbcommon
and Python 3. On Arch, the same list CI uses:

```bash
sudo pacman -S --needed base-devel cmake dbus python qt6-base qt6-declarative libxkbcommon xkeyboard-config ttf-dejavu
```

Then:

```bash
bin/build          # configure and build into build/
bin/test           # build, then run every test with ctest
bin/test -V        # arguments go to ctest: -V shows every test function
bin/test -R runner # only the tests whose name matches
bin/install        # build the Arch package and install it
```

There are three kinds of tests:

- `tests/<module>_tests.cpp`: one QtTest program per file. They use the
  stand-ins in `tests/fakes.h` (`FakeDesktop`, `FakeClock`,
  `FakeModelClient`, `FakeSecretStore`, `FakeNotifier`, `FakeRunLock`,
  `FakeProcessRunner`, `ScriptedHistoryStore`, `TempHome`).
- `tests/test_*.py`: Python `unittest` with the standard library only, against
  the built binary, with stand-in programs for `hyprctl`, `wl-copy`,
  `wl-paste`, `secret-tool` and `omarchy-notification-send` on `PATH` and a
  local HTTP server in place of Gemini.
- `tests/window/*_tests.cpp`: the window, rendered offscreen. Its parts are
  tested one by one, then the real QML is loaded and driven with key events.

No test needs a display or a network, and none may touch your home folder,
your clipboard or your keyring. That includes Qt's own cache of compiled QML
(`~/.cache/<program>/qmlcache`): the window's tests switch it off, and so do
`fixer open --demo` and `--grab`. A new `src/*.cpp`, `src/window/*.cpp`,
`tests/*_tests.cpp` or `tests/window/*_tests.cpp` needs no CMake change: all
are globbed. A new QML file needs a line in `src/window/window.qrc`. CI builds
and tests every push and pull request on Arch.

Read [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) before changing code. The
header of each module in `src/` is its contract: read it before its `.cpp`,
and keep the two in agreement.

## Rules that matter

The full list is "Rules for all code" in `docs/ARCHITECTURE.md`. In short:

1. **The user's text is private.** The selection, the prompt, the answer and
   window titles exist only in memory, on a program's stdin, in the HTTP body
   and in history files. Never in a program's arguments, an environment
   variable, a log line, a debug step, a notification or an `Error`. The API
   key exists only in memory, in the keyring and in one HTTP header.
2. **Errors are values.** Return `Result<T>` or a result struct; no
   exceptions. An `Error::message` is one English sentence ending with a
   period. Text from a tool or a server goes through `singleLine()` first.
3. **Programs run only through `ProcessRunner`**, always with a timeout.
4. **Time only through `Clock`**, so tests can control it. No sleeps.
5. **Files are written with `writeFileAtomically()`**; folders that hold user
   text are made with `ensurePrivateDirectory()`.
6. **Command output is English** and not translated: one sentence per error
   on stderr, exit code 0 or 1, `--json` prints one object with camelCase
   keys. Only notifications are translated.
7. **Style**: C++20, `namespace fixer`, `#pragma once`, four spaces, `m_` for
   members. Comments say why, in full sentences. No new dependencies. `src/`
   is flat and uses Qt 6 Core and Network only: it is the `fixer` binary,
   which a hotkey starts, and must not load a graphics library. Anything that
   needs Qt Gui or Qt Quick goes into `src/window/`.

Tests are named after the behaviour they prove, and the error paths are
tested too.

## Changing the window

The window is `src/window/`: C++ that decides, QML that lays out. Read "The
window" in `docs/ARCHITECTURE.md` first. What holds for every change:

- **Plain text only.** Every `Text`, `TextEdit` and `TextInput` sets
  `textFormat: Text.PlainText` (use `Mono.qml` for a line of text). The window
  shows text Fixer did not write; a test fails on any item that would render
  it as markup.
- **Nothing blocks.** The keyring, Gemini, the clipboard and other programs
  are reached through `WindowServices`, called through `Background`. Work
  that runs in the background touches only what it was given by value.
- **Every word is in the catalogs.** A text the window shows is `qsTr("…")`
  in QML, or wrapped in `QT_TR_NOOP` where the backend says it, and has an
  entry in `src/i18n/en.json` and `src/i18n/ru.json`. A test collects them
  all. A counted text is `qsTr("%n operations", "", count)` with its plural
  forms in both catalogs.
- **Every color comes from `theme`** and every key from `backend.keys`, so
  `window.json` keeps reaching them. A new command is a line in
  `WindowConfig::commands()`, a `Shortcut` in `Main.qml` and a description in
  the catalogs.
- **Look at it.** `build/fixer open --demo --grab shot.png` renders the
  window on made-up operations without a desktop; `--row`, `--show` and
  `--size` choose what the picture shows, and
  `FIXER_OMARCHY_CURRENT=<folder>` reads the colors from
  `<folder>/theme/colors.toml`. Try a light theme and a narrow window.

## Adding support for another desktop

Everything Fixer knows about the desktop is behind one interface, `Desktop`
in `src/desktop.h`. Version 1 has one implementation, `HyprlandDesktop` in
`src/hyprland.h`. Support for another desktop is another implementation of
that class; capture, delivery, the runner and the doctor do not change.

### The methods and what each must guarantee

| Method | Must do |
| --- | --- |
| `unavailableReason()` | Say why Fixer cannot work in this session (wrong desktop, a missing tool), or nothing when it can. Starts nothing that changes state. |
| `diagnose()` | Report the checks `session`, `compositor`, `clipboard` and `keys` for `fixer doctor`. Read-only: no key press, no clipboard change. |
| `activeWindow()` | Return the focused window: an address that identifies it, its class, title and tags. An Error with `NoActiveWindow` when there is none. |
| `isTerminal()` | Tell whether a window is a terminal, so Fixer uses Ctrl+Shift+C and does not paste there. |
| `pressKey(key, windowAddress)` | Press the key only if that window is still the active one, with **the window check and the press as one step**: no other window may receive the key between the two. Answer `Sent`, `WindowChanged` (nothing was sent) or `Rejected` with the desktop's answer in `detail`. |
| `releaseKey(key)` | Release the key **unconditionally**, whatever the window and whatever `pressKey()` answered, so no key ever stays down. |
| `readClipboard()` / `writeClipboard()` | Save the clipboard as it is (text exactly, or other content by one type) and put it back. |
| `setClipboardText()` / `clipboardText()` | Write UTF-8 text and read it back. A write with `ClipboardMark::Sensitive` must keep the entry out of clipboard managers. An empty clipboard or one without text is "no text", not an error. |
| `primaryText()` | Read the primary selection, for `strict_selection`. |

Every implementation also guarantees:

- **Bounded calls.** Every method is synchronous and returns within a timeout
  (`timing::toolTimeoutMs` for desktop tools). Nothing waits forever.
- **No focus changes.** Never activate, raise or focus a window; only check
  that the remembered one is still active.
- **Text only on stdin.** The user's text and the clipboard content go to a
  helper program on stdin, never in its arguments or environment. Window
  titles never go into a log line or an `Error`.
- **Programs only through `ProcessRunner`**, so the implementation can be
  tested with `FakeProcessRunner`.

### Wiring and tests

1. Write the class in `src/<desktop>.h` and `src/<desktop>.cpp`.
2. Choose it in `cli.cpp`, where the real implementations are wired, from the
   session's environment. Keep Hyprland's detection as it is.
3. Write `tests/<desktop>_tests.cpp` with `FakeProcessRunner`, the way
   `tests/hyprland_tests.cpp` does: the exact commands, every answer the
   desktop's tools can give, timeouts, and that text never appears in an
   argument.
4. Capture and delivery are tested in `tests/capture_tests.cpp` and
   `tests/delivery_tests.cpp` against `FakeDesktop`, which behaves as the
   contract says. Your implementation must give the same answers in the same
   situations, so those scenarios (window changed at the press, rejected key,
   unreadable clipboard, no selection, a terminal, cancellation) hold for it
   as well. If your desktop cannot honour one of them, say so in the pull
   request instead of weakening the test.

### Manual checks

Unit tests cannot see what an application does with a key. Before a pull
request, check by hand on the desktop, and list the results in the pull
request:

- [ ] Copy and paste work in a browser text field, in a mail client's compose
      window and in a chat application.
- [ ] One Ctrl+Z after a paste brings back the original text.
- [ ] With a second keyboard layout active (for example Russian), the hotkey
      works as with the first, and the letters you type right after a paste
      come out in the right layout.
- [ ] In a password field, Copy copies nothing and Fixer reports that no text
      is selected.
- [ ] In a terminal, Copy uses Ctrl+Shift+C and the result is left on the
      clipboard, not pasted.
- [ ] After a paste and after a run with nothing selected, the clipboard
      holds what it held before, and the clipboard manager shows no marker
      and no result.

### Sending keys elsewhere

Fixer depends on a way to send a key that the compositor allows and that can
be tied to one window. Hyprland offers that through its Lua dispatcher API.
Other Wayland compositors generally do not let one program send keys to
another.

The route planned for other desktops is a virtual keyboard through
`/dev/uinput`, sending Ctrl+Insert and Shift+Insert, which copy and paste
whatever the keyboard layout. It is not in version 1 for two reasons. Access
to `/dev/uinput` has to be granted once with administrator rights, and it then
lets any program of the user type keys, which is a large permission for a
small tool. And the author has no GNOME or KDE machine to test it on. The
remote desktop portal was considered and rejected, because it needs a
service that keeps running. A virtual keyboard also cannot check the window
and press in one step, so such an implementation must state how close it
gets to that guarantee.

## Releasing

1. Set the version in `CMakeLists.txt` (`project(fixer VERSION …)`) and in
   `pkgbuild/PKGBUILD` (`pkgver`), and give the section in `CHANGELOG.md` its
   date.
2. `bin/test`, then the manual checks above on a real desktop.
3. Tag `v<version>` and publish the release. A tarball that unpacks as
   `fixer-<version>/` takes its version from the folder name; any other build
   takes it from `-DFIXER_VERSION=<version>` or from `git describe`.
4. The package for the AUR is `pkgbuild/PKGBUILD` with the release tarball as
   its `source` (and its checksum), `cd fixer-$pkgver` in `build()` instead of
   `$startdir/..`, and `url` set to the repository.

## Reporting a bug without leaking text

Please include:

- The output of `fixer doctor --json`. It holds versions, tool checks and
  counts, not your text.
- The step timings of a failing run. With `FIXER_DEBUG=1`, a run prints lines
  such as `[fixer +   87ms] capture: copied 23 chars` to stderr: step names
  and numbers only. A run acts on the focused window, so start it from a
  terminal with a delay and switch to the window you want to test before it
  begins:

  ```bash
  sleep 3; FIXER_DEBUG=1 fixer run fix-grammar
  ```
- The command, its exit code and its error message.
- The application and window where it happened, in your own words.

Never attach history files from `~/.local/state/fixer/history/`, `fixer last`
or `fixer history --json` output: they contain your selected text, the
answers and window titles. Never post your API key; if you think it leaked,
revoke it with Google and run `fixer key set` again.
