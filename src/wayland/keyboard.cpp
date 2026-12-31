// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#include "wayland/keyboard.h"

#include <chrono>
#include <clocale>
#include <cstring>
#include <linux/input-event-codes.h>
#include <memory>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon-compose.h>
#include <xkbcommon/xkbcommon.h>

#include "base/event_loop.h"
#include "wayland/shell_surface.h"

namespace cutefish::ui::wayland {

// Evdev codes are xkb's less 8.
static constexpr uint32_t kEvdevToXkbOffset = 8;

// Whether the A key types a Latin letter in the layout; it does in every
// layout of the Latin script, though not always an A.
static bool typesLatin(xkb_keymap* keymap, xkb_layout_index_t layout)
{
    const xkb_keysym_t* symbols = nullptr;
    if (xkb_keymap_key_get_syms_by_level(keymap, KEY_A + kEvdevToXkbOffset, layout, 0, &symbols) < 1)
        return false;
    return symbols[0] >= XKB_KEY_a && symbols[0] <= XKB_KEY_z;
}

static bool allTypeLatin(xkb_keymap* keymap)
{
    const xkb_layout_index_t layouts = xkb_keymap_num_layouts_for_key(keymap, KEY_A + kEvdevToXkbOffset);
    for (xkb_layout_index_t layout = 0; layout < layouts; ++layout) {
        if (!typesLatin(keymap, layout))
            return false;
    }
    return true;
}

struct KeyboardListeners
{
    static void keymap(void* data, wl_keyboard*, uint32_t format, int32_t fd, uint32_t size)
    {
        auto* self = static_cast<Keyboard*>(data);
        if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) {
            close(fd);
            return;
        }
        void* map = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
        close(fd);
        if (map == MAP_FAILED)
            return;
        std::string text(static_cast<const char*>(map), strnlen(static_cast<const char*>(map), size));
        munmap(map, size);
        self->compileKeymap(std::move(text));
    }

    static void enter(void* data, wl_keyboard*, uint32_t, wl_surface* surface, wl_array*)
    {
        auto* self = static_cast<Keyboard*>(data);
        self->m_focus = surface ? static_cast<ShellSurface*>(wl_surface_get_user_data(surface))
                                : nullptr;
        if (self->m_focus)
            self->m_focus->delegate()->keyboardEnter();
    }

    static void leave(void* data, wl_keyboard*, uint32_t, wl_surface*)
    {
        auto* self = static_cast<Keyboard*>(data);
        self->stopRepeat();
        if (self->m_composeState)
            xkb_compose_state_reset(self->m_composeState);
        if (self->m_focus)
            self->m_focus->delegate()->keyboardLeave();
        self->m_focus = nullptr;
    }

    static void key(void* data, wl_keyboard*, uint32_t serial, uint32_t, uint32_t key,
                    uint32_t state)
    {
        auto* self = static_cast<Keyboard*>(data);
        if (state == WL_KEYBOARD_KEY_STATE_PRESSED && self->onKeyPressSerial)
            self->onKeyPressSerial(serial);
        self->handleKey(key, state);
    }

    static void modifiers(void* data, wl_keyboard*, uint32_t, uint32_t depressed, uint32_t latched,
                          uint32_t locked, uint32_t group)
    {
        static_cast<Keyboard*>(data)->handleModifiers(depressed, latched, locked, group);
    }

    static void repeatInfo(void* data, wl_keyboard*, int32_t rate, int32_t delay)
    {
        auto* self = static_cast<Keyboard*>(data);
        self->m_repeatRate = rate;
        self->m_repeatDelay = delay;
        // A rate of zero turns repeating off, also for a key held now.
        if (rate <= 0)
            self->stopRepeat();
    }

    static constexpr wl_keyboard_listener listener = {
        keymap, enter, leave, key, modifiers, repeatInfo,
    };
};

Keyboard::Keyboard(base::EventLoop& loop, wl_keyboard* keyboard)
    : m_loop(loop)
    , m_keyboard(keyboard)
{
    // Keys typed before the table is in are not composed.
    const char* locale = std::setlocale(LC_CTYPE, nullptr);
    m_composeJob = base::runInThread(
        [locale = std::string(locale ? locale : "C")] {
            xkb_context* context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
            xkb_compose_table* table = context ? xkb_compose_table_new_from_locale(context, locale.c_str(),
                                                                                  XKB_COMPOSE_COMPILE_NO_FLAGS)
                                               : nullptr;
            xkb_context_unref(context);
            return std::shared_ptr<xkb_compose_table>(table, xkb_compose_table_unref);
        },
        [this](std::shared_ptr<xkb_compose_table> table) {
            if (!table)
                return;
            m_composeTable = xkb_compose_table_ref(table.get());
            m_composeState = xkb_compose_state_new(m_composeTable, XKB_COMPOSE_STATE_NO_FLAGS);
        });
    wl_keyboard_add_listener(keyboard, &KeyboardListeners::listener, this);
}

Keyboard::~Keyboard()
{
    stopRepeat();
    wl_keyboard_release(m_keyboard);
    xkb_compose_state_unref(m_composeState);
    xkb_compose_table_unref(m_composeTable);
    xkb_state_unref(m_state);
    xkb_keymap_unref(m_keymap);
    xkb_keymap_unref(m_latinKeymap);
}

void Keyboard::compileKeymap(std::string text)
{
    m_keymapText = text;
    m_keymapJob = base::runInThread(
        [text = std::move(text)] {
            xkb_context* context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
            xkb_keymap* keymap = context ? xkb_keymap_new_from_string(context, text.c_str(), XKB_KEYMAP_FORMAT_TEXT_V1,
                                                                      XKB_KEYMAP_COMPILE_NO_FLAGS)
                                         : nullptr;
            xkb_keymap* latin = nullptr;
            if (keymap && !allTypeLatin(keymap)) {
                xkb_rule_names names = {};
                names.model = "pc101";
                names.layout = "us";
                names.variant = "";
                names.options = "";
                latin = xkb_keymap_new_from_names(context, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
            }
            xkb_context_unref(context);
            return std::pair(std::shared_ptr<xkb_keymap>(keymap, xkb_keymap_unref),
                             std::shared_ptr<xkb_keymap>(latin, xkb_keymap_unref));
        },
        [this](std::pair<std::shared_ptr<xkb_keymap>, std::shared_ptr<xkb_keymap>> keymaps) {
            setKeymap(keymaps.first.get(), keymaps.second.get());
        });
}

void Keyboard::setKeymap(xkb_keymap* keymap, xkb_keymap* latinKeymap)
{
    const std::optional<Modifiers> modifiers = m_pendingModifiers;
    const std::vector<std::pair<uint32_t, uint32_t>> keys = std::move(m_pendingKeys);
    m_pendingModifiers.reset();
    m_pendingKeys.clear();
    if (!keymap)
        return;
    xkb_state_unref(m_state);
    xkb_keymap_unref(m_keymap);
    xkb_keymap_unref(m_latinKeymap);
    m_keymap = xkb_keymap_ref(keymap);
    m_latinKeymap = latinKeymap ? xkb_keymap_ref(latinKeymap) : nullptr;
    m_state = xkb_state_new(keymap);
    if (modifiers)
        handleModifiers(modifiers->depressed, modifiers->latched, modifiers->locked, modifiers->group);
    for (const auto& [key, state] : keys)
        handleKey(key, state);
}

void Keyboard::handleModifiers(uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t group)
{
    if (m_keymapJob.isPending()) {
        m_pendingModifiers = Modifiers{depressed, latched, locked, group};
        return;
    }
    if (!m_state)
        return;
    xkb_state_update_mask(m_state, depressed, latched, locked, 0, 0, group);

    const auto active = [this](const char* name) {
        return xkb_state_mod_name_is_active(m_state, name, XKB_STATE_MODS_EFFECTIVE) > 0;
    };
    uint32_t modifiers = NoModifier;
    if (active(XKB_MOD_NAME_SHIFT))
        modifiers |= ShiftModifier;
    if (active(XKB_MOD_NAME_CTRL))
        modifiers |= ControlModifier;
    if (active(XKB_MOD_NAME_ALT))
        modifiers |= AltModifier;
    if (active(XKB_MOD_NAME_LOGO))
        modifiers |= SuperModifier;
    m_modifiers = modifiers;
}

void Keyboard::handleKey(uint32_t key, uint32_t state)
{
    if (m_keymapJob.isPending()) {
        m_pendingKeys.emplace_back(key, state);
        return;
    }
    if (!m_state)
        return;
    const uint32_t keycode = key + kEvdevToXkbOffset;
    const bool pressed = state == WL_KEYBOARD_KEY_STATE_PRESSED;

    KeyEvent event;
    if (!pressed) {
        if (keycode == m_repeatKeycode)
            stopRepeat();
        translate(keycode, false, &event);
        deliver(event, false);
        return;
    }

    if (!translate(keycode, true, &event))
        return;
    deliver(event, true);
    if (xkb_keymap_key_repeats(m_keymap, keycode))
        startRepeat(keycode);
}

void Keyboard::forget(ShellSurface* shell)
{
    if (m_focus == shell) {
        stopRepeat();
        m_focus = nullptr;
    }
}

bool Keyboard::translate(uint32_t keycode, bool compose, KeyEvent* event)
{
    xkb_keysym_t symbol = xkb_state_key_get_one_sym(m_state, keycode);
    char text[64] = {};
    bool composed = false;

    if (compose && m_composeState) {
        xkb_compose_state_feed(m_composeState, symbol);
        switch (xkb_compose_state_get_status(m_composeState)) {
        case XKB_COMPOSE_COMPOSING:
            return false;
        case XKB_COMPOSE_CANCELLED:
            xkb_compose_state_reset(m_composeState);
            return false;
        case XKB_COMPOSE_COMPOSED:
            symbol = xkb_compose_state_get_one_sym(m_composeState);
            xkb_compose_state_get_utf8(m_composeState, text, sizeof(text));
            xkb_compose_state_reset(m_composeState);
            composed = true;
            break;
        case XKB_COMPOSE_NOTHING:
            break;
        }
    }
    if (!composed)
        xkb_state_key_get_utf8(m_state, keycode, text, sizeof(text));

    // Control characters are what Ctrl turns letters into, not text.
    const unsigned char first = static_cast<unsigned char>(text[0]);
    if (text[1] == 0 && (first < 0x20 || first == 0x7f))
        text[0] = 0;

    event->key = symbol == XKB_KEY_ISO_Left_Tab ? XKB_KEY_Tab : xkb_keysym_to_lower(symbol);
    if (!composed)
        event->key = shortcutKey(keycode, event->key);
    event->keycode = keycode - kEvdevToXkbOffset;
    event->text = text;
    event->modifiers = m_modifiers;
    event->repeat = false;
    return true;
}

uint32_t Keyboard::shortcutKey(uint32_t keycode, uint32_t symbol) const
{
    // Without a modifier the key types, and AltGr types as well.
    if (!m_latinKeymap || !(m_modifiers & (ControlModifier | AltModifier | SuperModifier))
        || xkb_state_mod_name_is_active(m_state, "Mod5", XKB_STATE_MODS_EFFECTIVE) > 0)
        return symbol;
    // The arrows, the keypad and the like are the same everywhere.
    if ((symbol >= XKB_KEY_BackSpace && symbol <= XKB_KEY_Delete) || xkb_keysym_to_utf32(symbol) <= ' '
        || typesLatin(m_keymap, xkb_state_key_get_layout(m_state, keycode)))
        return symbol;
    const xkb_keysym_t* symbols = nullptr;
    if (xkb_keymap_key_get_syms_by_level(m_latinKeymap, keycode, 0, 0, &symbols) < 1)
        return symbol;
    return xkb_keysym_to_lower(symbols[0]);
}

void Keyboard::deliver(const KeyEvent& event, bool pressed)
{
    if (m_focus)
        m_focus->delegate()->key(event, pressed);
}

void Keyboard::startRepeat(uint32_t keycode)
{
    stopRepeat();
    if (m_repeatRate <= 0)
        return;
    m_repeatKeycode = keycode;
    m_repeatTimer = m_loop.startTimer(std::chrono::milliseconds(m_repeatDelay), false, [this] {
        repeatKey();
        const auto interval = std::chrono::nanoseconds(1000000000 / m_repeatRate);
        m_repeatTimer = m_loop.startTimer(interval, true, [this] { repeatKey(); });
    });
}

void Keyboard::repeatKey()
{
    KeyEvent event;
    translate(m_repeatKeycode, false, &event);
    event.repeat = true;
    deliver(event, true);
}

void Keyboard::stopRepeat()
{
    if (m_repeatTimer)
        m_loop.stopTimer(m_repeatTimer);
    m_repeatTimer = 0;
    m_repeatKeycode = 0;
}

} // namespace cutefish::ui::wayland
