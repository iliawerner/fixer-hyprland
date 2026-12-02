#pragma once

#include <QString>

namespace fixer {

// The layout configuration of a keyboard, as `hyprctl devices -j` reports it.
struct KeyboardLayout {
    QString rules;
    QString model;
    QString layout;   // "us,ru"
    QString variant;  // ","
    QString options;
};

// The XKB keycodes of the keys that carry Latin c and v.
struct LatinKeycodes {
    int c = 54;            // the C key of an ordinary keyboard
    int v = 55;
    bool resolved = false; // false: the defaults above, because the keymap could not be read
    QString layoutName;    // the layout the codes were found in, for `fixer doctor`
};

// Finds the keys by code, because a key *name* is useless for a synthetic
// press: Hyprland looks a name up only in the layout that is active on the
// last used keyboard, so "C" is not found while the Russian layout is on. A
// synthetic key is delivered in the first layout group, and an application
// that sees a non-Latin letter there falls back to its first Latin layout; so
// the right key is the one that gives c (or v) in the first layout that has
// it. Compiled without libxkbcommon, or when the keymap cannot be built, the
// result is the ordinary 54 and 55 with `resolved` false.
LatinKeycodes resolveLatinKeycodes(const KeyboardLayout &layout);

// "code:54": the only form a key setting may take besides "auto". Anything
// else is refused before it could reach the Lua expression sent to Hyprland.
bool isValidKeySpec(const QString &spec);

} // namespace fixer
