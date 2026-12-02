#include "keycodes.h"

#include <QByteArray>
#include <QRegularExpression>

#ifdef FIXER_HAVE_XKBCOMMON
#include <xkbcommon/xkbcommon.h>
#endif

namespace fixer {

#ifdef FIXER_HAVE_XKBCOMMON
namespace {

// The keymap with everything it needs freed in one place, so every early
// return below releases the library's objects.
class Keymap {
public:
    explicit Keymap(const KeyboardLayout &layout) {
        // NO_ENVIRONMENT_NAMES: the XKB_DEFAULT_* variables of whoever started
        // Fixer must not fill in fields that Hyprland left empty; Hyprland
        // itself does not read them either.
        m_context = xkb_context_new(XKB_CONTEXT_NO_ENVIRONMENT_NAMES);
        if (!m_context)
            return;
        // The library prints its compile errors to stderr, which would land in
        // the output of `fixer doctor` and in the hotkey's journal. A failure
        // is already reported through `resolved`.
        xkb_context_set_log_level(m_context, XKB_LOG_LEVEL_CRITICAL);
        m_keymap = build(layout, true);
        // A misspelt option should not cost the whole keymap: the options
        // rarely move c or v, the layouts do.
        if (!m_keymap && !layout.options.isEmpty())
            m_keymap = build(layout, false);
    }
    ~Keymap() {
        if (m_keymap)
            xkb_keymap_unref(m_keymap);
        if (m_context)
            xkb_context_unref(m_context);
    }
    Keymap(const Keymap &) = delete;
    Keymap &operator=(const Keymap &) = delete;

    xkb_keymap *get() const { return m_keymap; }

private:
    xkb_keymap *build(const KeyboardLayout &layout, bool withOptions) {
        const QByteArray rules = layout.rules.toUtf8();
        const QByteArray model = layout.model.toUtf8();
        const QByteArray layouts = layout.layout.toUtf8();
        const QByteArray variant = layout.variant.toUtf8();
        const QByteArray options = layout.options.toUtf8();
        xkb_rule_names names{};
        // A null field means "the library's default", which is what Hyprland
        // uses for a field the configuration leaves empty.
        names.rules = orNull(rules);
        names.model = orNull(model);
        names.layout = orNull(layouts);
        names.variant = orNull(variant);
        names.options = withOptions ? orNull(options) : nullptr;
        return xkb_keymap_new_from_names(m_context, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
    }

    static const char *orNull(const QByteArray &value) { return value.isEmpty() ? nullptr : value.constData(); }

    xkb_context *m_context = nullptr;
    xkb_keymap *m_keymap = nullptr;
};

// The lowest keycode whose key gives `symbol` at level 0 in `layoutIndex`, or
// 0 when no key of that layout does. Keys that have fewer layouts than the
// keymap are skipped instead of letting the library wrap the index around,
// so a key only counts for a layout it really belongs to.
xkb_keycode_t keyGiving(xkb_keymap *keymap, xkb_layout_index_t layoutIndex, xkb_keysym_t symbol) {
    const xkb_keycode_t first = xkb_keymap_min_keycode(keymap);
    const xkb_keycode_t last = xkb_keymap_max_keycode(keymap);
    for (xkb_keycode_t keycode = first; keycode <= last; ++keycode) {
        if (layoutIndex >= xkb_keymap_num_layouts_for_key(keymap, keycode))
            continue;
        const xkb_keysym_t *symbols = nullptr;
        const int count = xkb_keymap_key_get_syms_by_level(keymap, keycode, layoutIndex, 0, &symbols);
        for (int index = 0; index < count; ++index)
            if (symbols[index] == symbol)
                return keycode;
    }
    return 0;
}

struct Found {
    xkb_keycode_t keycode = 0;
    xkb_layout_index_t layoutIndex = 0;
};

// The key that gives `symbol` in the first layout, in order, that has one.
Found firstKeyGiving(xkb_keymap *keymap, xkb_keysym_t symbol) {
    const xkb_layout_index_t layouts = xkb_keymap_num_layouts(keymap);
    for (xkb_layout_index_t layoutIndex = 0; layoutIndex < layouts; ++layoutIndex) {
        const xkb_keycode_t keycode = keyGiving(keymap, layoutIndex, symbol);
        if (keycode != 0)
            return Found{keycode, layoutIndex};
    }
    return {};
}

} // namespace
#endif

LatinKeycodes resolveLatinKeycodes(const KeyboardLayout &layout) {
#ifdef FIXER_HAVE_XKBCOMMON
    const Keymap keymap(layout);
    if (!keymap.get())
        return {};
    const Found c = firstKeyGiving(keymap.get(), XKB_KEY_c);
    const Found v = firstKeyGiving(keymap.get(), XKB_KEY_v);
    // Both or neither: a pair where one half is a guess would paste with the
    // wrong key and look like it worked.
    if (c.keycode == 0 || v.keycode == 0)
        return {};
    LatinKeycodes codes;
    codes.c = static_cast<int>(c.keycode);
    codes.v = static_cast<int>(v.keycode);
    codes.resolved = true;
    if (const char *name = xkb_keymap_layout_get_name(keymap.get(), c.layoutIndex))
        codes.layoutName = QString::fromUtf8(name);
    return codes;
#else
    Q_UNUSED(layout);
    return {};
#endif
}

bool isValidKeySpec(const QString &spec) {
    // Anchored with \A and \z: a plain `$` would also accept a trailing
    // newline, and the spec goes into a Lua string.
    static const QRegularExpression pattern(QRegularExpression::anchoredPattern("code:[0-9]{1,4}"));
    return pattern.match(spec).hasMatch();
}

} // namespace fixer
