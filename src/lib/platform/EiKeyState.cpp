/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025 Deskflow Devs.
 * SPDX-FileCopyrightText: (C) 2024 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2022 Red Hat, Inc.
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "platform/EiKeyState.h"

#include "base/Log.h"
#include "common/Settings.h"
#include "deskflow/AppUtil.h"
#include "platform/XDGKeyUtil.h"

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace deskflow {

EiKeyState::EiKeyState(EiComputer *computer, IEventQueue *events)
    : KeyState(
          events, AppUtil::instance().getKeyboardLayoutList(), Settings::value(Settings::Client::LanguageSync).toBool()
      ),
      m_computer{computer}
{
  m_xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);

  // FIXME: PrimaryClient->enable() calls into our keymap, so we must have
  // one during initial startup - even before we know what our actual keymap is.
  // Once we get the actual keymap from EIS, we swap it out so hopefully that's
  // enough.
  initDefaultKeymap();

  if (Settings::value(Settings::Client::UhidKeyboard).toBool()) {
    m_uhid = std::make_unique<UhidKeyboard>();
    if (!m_uhid->isAvailable())
      m_uhid.reset();
  }
}

void EiKeyState::initDefaultKeymap()
{
  if (m_xkbKeymap) {
    xkb_keymap_unref(m_xkbKeymap);
  }
  m_xkbKeymap = xkb_keymap_new_from_names(m_xkb, nullptr, XKB_KEYMAP_COMPILE_NO_FLAGS);

  if (m_xkbState) {
    xkb_state_unref(m_xkbState);
  }
  m_xkbState = xkb_state_new(m_xkbKeymap);
}

void EiKeyState::init(int fd, size_t len)
{
  auto buffer = std::make_unique<char[]>(len + 1);
  lseek(fd, 0, SEEK_SET);

  if (auto sz = read(fd, buffer.get(), len); (size_t)sz < len) {
    LOG_WARN("failed to create xkb context: %s", strerror(errno));
    return;
  }

  // See xkbcommon/libxkbcommon issue #307, xkb_keymap_new_from_buffer fails if
  // we have a terminating null byte. Since we can't control whether the other
  // end sends that byte, enforce null-termination in our buffer and pass the
  // whole thing as string.

  buffer[len] = '\0'; // guarantee null-termination
  auto keymap = xkb_keymap_new_from_string(m_xkb, buffer.get(), XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
  if (!keymap) {
    LOG_WARN("failed to compile keymap, falling back to defaults");
    // Falling back to layout "us" is a lot more useful than segfaulting
    initDefaultKeymap();
    return;
  }

  if (m_xkbKeymap) {
    xkb_keymap_unref(m_xkbKeymap);
  }
  m_xkbKeymap = keymap;

  if (m_xkbState) {
    xkb_state_unref(m_xkbState);
  }
  m_xkbState = xkb_state_new(m_xkbKeymap);
}

EiKeyState::~EiKeyState()
{
  xkb_context_unref(m_xkb);
  xkb_keymap_unref(m_xkbKeymap);
  xkb_state_unref(m_xkbState);
}

bool EiKeyState::fakeCtrlAltDel()
{
  // pass keys through unchanged
  return false;
}

KeyModifierMask EiKeyState::pollActiveModifiers() const
{
  const auto effectiveMask = xkb_state_serialize_mods(m_xkbState, XKB_STATE_MODS_EFFECTIVE);
  const auto lockedMask = xkb_state_serialize_mods(m_xkbState, XKB_STATE_MODS_LOCKED);
  return convertModMask(effectiveMask) | convertModMask(lockedMask, true);
}

std::int32_t EiKeyState::pollActiveGroup() const
{
  return xkb_state_serialize_layout(m_xkbState, XKB_STATE_LAYOUT_EFFECTIVE);
}

void EiKeyState::pollPressedKeys(KeyButtonSet &) const
{
  // FIXME
  return;
}

std::uint32_t EiKeyState::convertModMask(xkb_mod_mask_t xkbModMaskIn, bool mapMod2ToNumLock) const
{
  // This is our own modifier mask, not xkb's.
  std::uint32_t modMaskOut = 0;

  for (xkb_mod_index_t xkbModIdx = 0; xkbModIdx < xkb_keymap_num_mods(m_xkbKeymap); xkbModIdx++) {
    const char *name = xkb_keymap_mod_get_name(m_xkbKeymap, xkbModIdx);

#ifdef HAVE_XKB_KEYMAP_MOD_GET_MASK
    // Available since xkbcommon v1.10
    // Note: xkb_keymap_mod_get_mask2 was added in v1.11 which accepts xkb_mod_index_t.
    const auto xkbModMask = xkb_keymap_mod_get_mask(m_xkbKeymap, name);
#else
    // HACK: in older xkbcommon we need to create the mask manually from the index.
    const xkb_mod_mask_t xkbModMask = (1 << xkbModIdx);
#endif

    // Skip modifiers that have no XKB mask (not mapped to any real modifier)
    // or are inactive. Without the xkbModMask == 0 check, modifiers with mask 0
    // incorrectly pass the test (0 & 0 == 0) and get processed as "active".
    if (xkbModMask == 0 || (xkbModMaskIn & xkbModMask) != xkbModMask)
      continue;

    /* added in libxkbcommon 1.8.0 in the same commit so we have all or none */
#ifndef XKB_VMOD_NAME_ALT
    static const auto XKB_VMOD_NAME_ALT = "Alt";
    static const auto XKB_VMOD_NAME_LEVEL3 = "LevelThree";
    static const auto XKB_VMOD_NAME_LEVEL5 = "LevelFive";
    static const auto XKB_VMOD_NAME_META = "Meta";
    static const auto XKB_VMOD_NAME_NUM = "NumLock";
    static const auto XKB_VMOD_NAME_SCROLL = "ScrollLock";
    static const auto XKB_VMOD_NAME_SUPER = "Super";
    static const auto XKB_VMOD_NAME_HYPER = "Hyper";
    static const auto XKB_MOD_NAME_MOD2 = "Mod2";
    static const auto XKB_MOD_NAME_MOD3 = "Mod3";
    static const auto XKB_MOD_NAME_MOD5 = "Mod5";
#endif

    // From wismill (xkbcommon maintainer):
    // Meta is usually encoded like Alt, i.e. to Mod1. In that case, both share the same state.
    // Added to that, if KDE interprets Meta as Super (the logo key), then it might explain the mess.

    if (strcmp(XKB_MOD_NAME_SHIFT, name) == 0)
      modMaskOut |= (1 << kKeyModifierBitShift);
    else if (strcmp(XKB_MOD_NAME_CAPS, name) == 0)
      modMaskOut |= (1 << kKeyModifierBitCapsLock);
    else if (strcmp(XKB_MOD_NAME_CTRL, name) == 0)
      modMaskOut |= (1 << kKeyModifierBitControl);
    else if (strcmp(XKB_MOD_NAME_ALT, name) == 0 || strcmp(XKB_VMOD_NAME_ALT, name) == 0)
      modMaskOut |= (1 << kKeyModifierBitAlt);
    else if (strcmp(XKB_MOD_NAME_LOGO, name) == 0 ||   // aka windows/command key
             strcmp(XKB_VMOD_NAME_SUPER, name) == 0 || // virtual; usually mapped to logo key
             strcmp(XKB_VMOD_NAME_HYPER, name) == 0)   // virtual; often mapped to caps lock key
      modMaskOut |= (1 << kKeyModifierBitSuper);
    else if (strcmp(XKB_MOD_NAME_MOD5, name) == 0 || strcmp(XKB_VMOD_NAME_LEVEL3, name) == 0)
      modMaskOut |= (1 << kKeyModifierBitAltGr);
    else if (strcmp(XKB_VMOD_NAME_LEVEL5, name) == 0)
      modMaskOut |= (1 << kKeyModifierBitLevel5Lock);
    else if (strcmp(XKB_VMOD_NAME_NUM, name) == 0 || (mapMod2ToNumLock && strcmp(XKB_MOD_NAME_MOD2, name) == 0))
      modMaskOut |= (1 << kKeyModifierBitNumLock);
    else if (strcmp(XKB_VMOD_NAME_SCROLL, name) == 0)
      modMaskOut |= (1 << kKeyModifierBitScrollLock);
    else if ((strcmp(XKB_VMOD_NAME_META, name) == 0) || // virtual; the old meta (not the new meta/super/logo key)
             (!mapMod2ToNumLock && strcmp(XKB_MOD_NAME_MOD2, name) == 0) || // spare, sometimes mapped to num lock.
             (strcmp(XKB_MOD_NAME_MOD3, name) == 0) // spare, could be mapped to alt_r, caps lock, scroll lock, etc.
    )
      LOG_VERBOSE("modifier mask %s ignored", name);
    else
      LOG_WARN("modifier mask %s not accounted for, this is a bug", name);
  }

  return modMaskOut;
}

// Only way to figure out whether a key is a modifier key is to press it,
// check if a modifier changed state and then release it again.
// Luckily xkbcommon allows us to do this in a separate state.
void EiKeyState::assignGeneratedModifiers(std::uint32_t keycode, deskflow::KeyMap::KeyItem &item)
{
  xkb_mod_mask_t xkbModMask = 0;
  auto state = xkb_state_new(m_xkbKeymap);

  if (enum xkb_state_component changed = xkb_state_update_key(state, keycode, XKB_KEY_DOWN); changed) {
    for (xkb_mod_index_t m = 0; m < xkb_keymap_num_mods(m_xkbKeymap); m++) {
      if (xkb_state_mod_index_is_active(state, m, XKB_STATE_MODS_LOCKED))
        item.m_lock = true;

      if (xkb_state_mod_index_is_active(state, m, XKB_STATE_MODS_EFFECTIVE)) {
        xkbModMask |= (1 << m);
      }
    }
  }
  xkb_state_update_key(state, keycode, XKB_KEY_UP);
  xkb_state_unref(state);

  item.m_generates = convertModMask(xkbModMask);
}

void EiKeyState::getKeyMap(deskflow::KeyMap &keyMap)
{
  auto minKeycode = xkb_keymap_min_keycode(m_xkbKeymap);
  auto maxKeycode = xkb_keymap_max_keycode(m_xkbKeymap);

  // X keycodes are evdev keycodes + 8 (libei gives us evdev keycodes)
  for (auto keycode = minKeycode; keycode <= maxKeycode; keycode++) {

    // skip keys with no groups (they generate no symbols)
    if (xkb_keymap_num_layouts_for_key(m_xkbKeymap, keycode) == 0)
      continue;

    for (auto group = 0U; group < xkb_keymap_num_layouts(m_xkbKeymap); group++) {
      for (auto level = 0U; level < xkb_keymap_num_levels_for_key(m_xkbKeymap, keycode, group); level++) {
        const xkb_keysym_t *syms;
        xkb_mod_mask_t masks[64];
        auto nmasks = xkb_keymap_key_get_mods_for_level(m_xkbKeymap, keycode, group, level, masks, 64);
        auto nsyms = xkb_keymap_key_get_syms_by_level(m_xkbKeymap, keycode, group, level, &syms);

        if (nsyms == 0)
          continue;

        if (nsyms > 1)
          LOG_WARN("multiple keysyms per keycode are not supported, keycode %d", keycode);

        xkb_keysym_t keysym = syms[0];

        // For debugging only
        char keysymName[128] = {0};
        xkb_keysym_get_name(keysym, keysymName, sizeof(keysymName));

        // Skip XF86_Switch_VT_* keysyms - these are local VT switching actions
        // that shouldn't be sent over the network. They appear in newer
        // xkeyboard-config on level 5 of function keys with CTRL+ALT type.
        if (strncmp(keysymName, "XF86_Switch_VT_", 15) == 0) {
          LOG_VERBOSE("skipping VT switch keysym %s for keycode %d", keysymName, keycode);
          continue;
        }

        deskflow::KeyMap::KeyItem item{};
        KeySym sym = keysym;
        item.m_id = XDGKeyUtil::mapKeySymToKeyID(sym);
        item.m_button = static_cast<KeyButton>(keycode) - 8; // X keycode offset
        item.m_group = group;

        // xkb_keymap_key_get_mods_for_level() returns ALL modifier combinations
        // that lead to this level. For example, with CTRL+ALT type, Level1 (F1) can
        // be accessed via None, Control, or Alt. We want the SIMPLEST (fewest bits)
        // combination, not the OR of all combinations.
        //
        // For modSensitive, we only OR modifiers from this level, not all levels.
        // This prevents marking F1 as sensitive to Ctrl+Alt just because Level5
        // (which we skip) uses those modifiers.
        uint32_t modSensitive = 0;
        uint32_t modRequired = 0xFFFFFFFF;
        int minBits = 32;
        for (std::size_t m = 0; m < nmasks; m++) {
          modSensitive |= masks[m];
          int bits = __builtin_popcount(masks[m]);
          if (bits < minBits) {
            minBits = bits;
            modRequired = masks[m];
          }
        }
        if (modRequired == 0xFFFFFFFF) {
          modRequired = 0; // No masks found, use no modifiers
        }
        item.m_sensitive = convertModMask(modSensitive);
        item.m_required = convertModMask(modRequired);

        assignGeneratedModifiers(keycode, item);

        // add capslock version of key is sensitive to capslock
        if (item.m_sensitive & KeyModifierShift && item.m_sensitive & KeyModifierCapsLock) {
          item.m_required &= ~KeyModifierShift;
          item.m_required |= KeyModifierCapsLock;
          keyMap.addKeyEntry(item);
          item.m_required |= KeyModifierShift;
          item.m_required &= ~KeyModifierCapsLock;
        }

        keyMap.addKeyEntry(item);
      }
    }
  }

  // allow composition across groups
  keyMap.allowGroupSwitchDuringCompose();
}

void EiKeyState::fakeKey(const Keystroke &keystroke)
{
  if (keystroke.m_type != Keystroke::KeyType::Button)
    return;

  LOG_VERBOSE(
      "fake key: %03x (%08x) %s", keystroke.m_data.m_button.m_button, keystroke.m_data.m_button.m_client,
      keystroke.m_data.m_button.m_press ? "down" : "up"
  );
  const auto button = keystroke.m_data.m_button.m_button;
  const bool press = keystroke.m_data.m_button.m_press;
  // fork: text edit keys already released this Mac modifier; its real release is dropped
  if (m_textEditSuppressed.erase(button) && !press)
    return;
  m_computer->fakeKey(button, press);
}

KeyID EiKeyState::mapKeyFromKeyval(uint32_t keyval) const
{
  // Get the base keysym from level 0, ignoring current modifiers.
  // We need this because with newer xkeyboard-config, function keys use CTRL+ALT type,
  // and xkb_state_key_get_one_sym() would return XF86_Switch_VT_* when Ctrl+Alt are
  // pressed, instead of F1. We want to send F1 + modifiers to the server, not the
  // VT switch action.
  const auto shifted = xkb_keymap_num_levels_for_key(m_xkbKeymap, keyval, 0);
  const xkb_keysym_t *syms;
  int nsyms = xkb_keymap_key_get_syms_by_level(m_xkbKeymap, keyval, 0, shifted, &syms);

  xkb_keysym_t xkbKeysym;
  if (nsyms > 0) {
    xkbKeysym = syms[0];
  } else {
    // Fallback to state-based lookup if level 0 has no symbols
    xkbKeysym = xkb_state_key_get_one_sym(m_xkbState, keyval);
  }

  auto keysym = static_cast<KeySym>(xkbKeysym);
  KeyID keyid = XDGKeyUtil::mapKeySymToKeyID(keysym);
  LOG_VERBOSE("mapped key: code=%d keysym=0x%04lx to keyID=%d", keyval, keysym, keyid);

  return keyid;
}

void EiKeyState::updateXkbState(uint32_t keyval, bool isPressed)
{
  LOG_VERBOSE("update key state: keyval=%d pressed=%i", keyval, isPressed);
  xkb_state_update_key(m_xkbState, keyval, isPressed ? XKB_KEY_DOWN : XKB_KEY_UP);
}

void EiKeyState::updateLockedModifiers(xkb_mod_mask_t lockedMods)
{
  // The compositor's lock state (Caps/Num/Scroll Lock) is authoritative; it
  // also covers locks toggled while we weren't seeing the key events.
  const auto depressedMods = xkb_state_serialize_mods(m_xkbState, XKB_STATE_MODS_DEPRESSED);
  const auto latchedMods = xkb_state_serialize_mods(m_xkbState, XKB_STATE_MODS_LATCHED);
  const auto depressedLayout = xkb_state_serialize_layout(m_xkbState, XKB_STATE_LAYOUT_DEPRESSED);
  const auto latchedLayout = xkb_state_serialize_layout(m_xkbState, XKB_STATE_LAYOUT_LATCHED);
  const auto lockedLayout = xkb_state_serialize_layout(m_xkbState, XKB_STATE_LAYOUT_LOCKED);
  xkb_state_update_mask(
      m_xkbState, depressedMods, latchedMods, lockedMods, depressedLayout, latchedLayout, lockedLayout
  );
}

void EiKeyState::clearStaleModifiers()
{
  const auto lockedMods = xkb_state_serialize_mods(m_xkbState, XKB_STATE_MODS_LOCKED);
  const auto lockedLayout = xkb_state_serialize_layout(m_xkbState, XKB_STATE_LAYOUT_LOCKED);

  // Recreate the XKB state to clear stuck depressed modifiers that happen when
  // modifier keys are pressed on the client and released on the server. Locked
  // modifiers are real keyboard state; do not clear NumLock/CapsLock/ScrollLock
  // during computer transitions.
  if (m_xkbState) {
    xkb_state_unref(m_xkbState);
  }
  m_xkbState = xkb_state_new(m_xkbKeymap);
  xkb_state_update_mask(m_xkbState, 0, 0, lockedMods, 0, 0, lockedLayout);
}
// ---------------------------------------------------------------------------
// fork: macOS text editing keys on Linux (2026-12-11).
//
// The server sends Mac Control as Super (modifierCtrl=super; this machine's xkb option
// homelab:mac_ctrl turns it into Super+Ctrl), Mac Command as Control and Mac Option as Alt.
// Programs need plain keys ("Home" for line start, "Ctrl+Left" for word left), so the held Mac
// modifier has to be released first. The compositor counts presses per key across all devices, so
// only the device that pressed it (this one) can release it. Order, so no program sees a lone
// modifier tap (Firefox and VS Code open the menu bar on a lone Alt): press the output modifiers,
// release the Mac modifier, send the key, release the output modifiers. The Mac modifier then stays
// released ("suppressed") until the user lets go of it (that release is dropped) or presses a key
// that is not translated (the modifier is pressed again first, so Command+Left then Command+C still
// copies). In terminals nothing is translated (like macOS, the shell handles Control+A itself); the
// GNOME extension homelab-keys writes the focus kind to $XDG_RUNTIME_DIR/homelab-keys/focus
// ("terminal" or "other") on every focus change.
//
// Table: $DESKFLOW_TEXT_EDIT_KEYS or /etc/homelab-intel-mbp/text-keys.conf (absent = feature off),
// reloaded when its modification time changes.

namespace {
std::string textEditTablePath()
{
  if (const char *env = std::getenv("DESKFLOW_TEXT_EDIT_KEYS"); env && *env)
    return env;
  return "/etc/homelab-intel-mbp/text-keys.conf";
}

std::string focusFilePath()
{
  const char *runtime = std::getenv("XDG_RUNTIME_DIR");
  if (!runtime || !*runtime)
    return {};
  return std::string(runtime) + "/homelab-keys/focus";
}

long long fileStamp(const std::string &path)
{
  struct stat st{};
  if (stat(path.c_str(), &st) != 0)
    return -1;
  return static_cast<long long>(st.st_mtim.tv_sec) * 1000000000LL + st.st_mtim.tv_nsec;
}
} // namespace

bool EiKeyState::focusIsTerminal()
{
  const auto path = focusFilePath();
  std::ifstream in(path);
  std::string kind;
  if (!(in >> kind)) {
    // no extension running: do not translate, a terminal could be in front
    if (!m_textEditFocusWarned)
      LOG_WARN("text edit keys: focus file %s missing, not translating", path.c_str());
    m_textEditFocusWarned = true;
    return true;
  }
  m_textEditFocusWarned = false;
  return kind != "other";
}

const TextEditKeys::Sequence *EiKeyState::textEditSequence(KeyID id, KeyModifierMask mask)
{
  const auto chord = TextEditKeys::chordFor(mask);
  if (chord == TextEditKeys::Chord::None)
    return nullptr;

  if (m_textEditPath.empty())
    m_textEditPath = textEditTablePath();
  if (const auto stamp = fileStamp(m_textEditPath); stamp != m_textEditStamp) {
    m_textEditStamp = stamp;
    std::ifstream in(m_textEditPath);
    std::stringstream text;
    text << in.rdbuf();
    std::vector<std::string> errors;
    m_textEditKeys.parse(stamp < 0 ? std::string() : text.str(), &errors);
    for (const auto &e : errors)
      LOG_WARN("text edit keys: %s: %s", m_textEditPath.c_str(), e.c_str());
    LOG_INFO("text edit keys: %zu entries from %s", m_textEditKeys.size(), m_textEditPath.c_str());
  }

  const auto *seq = m_textEditKeys.lookup(chord, id, (mask & KeyModifierShift) != 0);
  if (!seq || focusIsTerminal())
    return nullptr;
  return seq;
}

std::uint32_t EiKeyState::evdevCodeForKeysym(std::uint32_t keysym) const
{
  const auto min = xkb_keymap_min_keycode(m_xkbKeymap);
  const auto max = xkb_keymap_max_keycode(m_xkbKeymap);
  for (auto keycode = min; keycode <= max; keycode++) {
    const xkb_keysym_t *syms;
    if (xkb_keymap_key_get_syms_by_level(m_xkbKeymap, keycode, 0, 0, &syms) > 0 && syms[0] == keysym)
      return keycode - 8;
  }
  return 0;
}

std::vector<std::uint32_t> EiKeyState::heldKeysProducing(std::initializer_list<std::uint32_t> keysyms) const
{
  std::vector<std::uint32_t> held;
  const auto min = xkb_keymap_min_keycode(m_xkbKeymap);
  const auto max = xkb_keymap_max_keycode(m_xkbKeymap);
  for (auto keycode = min; keycode <= max; keycode++) {
    const xkb_keysym_t *syms;
    if (xkb_keymap_key_get_syms_by_level(m_xkbKeymap, keycode, 0, 0, &syms) <= 0)
      continue;
    for (const auto sym : keysyms) {
      if (syms[0] == sym && isKeyDown(static_cast<KeyButton>(keycode - 8))) {
        held.push_back(keycode - 8);
        break;
      }
    }
  }
  return held;
}

void EiKeyState::sendTextEdit(const TextEditKeys::Sequence &seq, KeyModifierMask mask)
{
  // the Mac modifier keys we hold, as this machine's keymap names them
  std::vector<std::uint32_t> source;
  switch (TextEditKeys::chordFor(mask)) {
  case TextEditKeys::Chord::Control:
    source = heldKeysProducing({XKB_KEY_Super_L, XKB_KEY_Super_R});
    break;
  case TextEditKeys::Chord::Command:
    source = heldKeysProducing({XKB_KEY_Control_L, XKB_KEY_Control_R});
    break;
  case TextEditKeys::Chord::Option:
    source = heldKeysProducing({XKB_KEY_Alt_L, XKB_KEY_Alt_R, XKB_KEY_Meta_L, XKB_KEY_Meta_R});
    break;
  case TextEditKeys::Chord::None:
    return;
  }
  const auto shiftCode = evdevCodeForKeysym(XKB_KEY_Shift_L);
  const auto controlCode = evdevCodeForKeysym(XKB_KEY_Control_L);
  const bool shiftHeld = (mask & KeyModifierShift) != 0;
  auto isSource = [&](std::uint32_t code) { return std::find(source.begin(), source.end(), code) != source.end(); };

  bool first = true;
  for (const auto &step : seq) {
    const auto code = evdevCodeForKeysym(step.keysym);
    if (!code) {
      LOG_WARN("text edit keys: no key produces keysym 0x%04x", step.keysym);
      continue;
    }
    // output modifiers; a Command chord that outputs Control just keeps holding it
    std::vector<std::uint32_t> add;
    if (step.shift && !shiftHeld && shiftCode)
      add.push_back(shiftCode);
    bool keepControl = false;
    if (step.control && controlCode) {
      if (isSource(controlCode) && !m_textEditSuppressed.count(controlCode))
        keepControl = true;
      else
        add.push_back(controlCode);
    }
    for (const auto mod : add)
      m_computer->fakeKey(mod, true);
    if (first) {
      for (const auto src : source) {
        if (m_textEditSuppressed.count(src) || (keepControl && src == controlCode))
          continue;
        m_computer->fakeKey(src, false);
        m_textEditSuppressed.insert(src);
      }
      first = false;
    }
    m_computer->fakeKey(code, true);
    m_computer->fakeKey(code, false);
    for (auto it = add.rbegin(); it != add.rend(); ++it)
      m_computer->fakeKey(*it, false);
  }
}

void EiKeyState::restoreSuppressedModifiers()
{
  for (const auto code : m_textEditSuppressed)
    m_computer->fakeKey(code, true);
  m_textEditSuppressed.clear();
}

// fork: with the virtual keyboard, the server's key (button = macOS virtual key code + 1) is pressed
// by position there; the kernel repeats it and HID-BPF/xkb apply the Mac keyboard rules. Keys without
// a HID usage (none on a US Mac keyboard) still go through libei below.
namespace {
std::uint32_t macVirtualKey(KeyButton button)
{
  return button == 0 ? 0xffff : static_cast<std::uint32_t>(button - 1);
}
} // namespace

void EiKeyState::fakeAllKeysUp()
{
  if (m_uhid)
    m_uhid->releaseAll();
  KeyState::fakeAllKeysUp();
}

void EiKeyState::fakeKeyDown(KeyID id, KeyModifierMask mask, KeyButton button, const std::string &lang)
{
  if (m_uhid && m_uhid->press(macVirtualKey(button)))
    return;
  if (const auto *seq = textEditSequence(id, mask)) {
    LOG_DEBUG("text edit keys: key %04x (mask %04x) -> %zu keys", id, mask, seq->size());
    m_textEditButtons.insert(button);
    sendTextEdit(*seq, mask);
    return;
  }
  // a key that is not translated gets the suppressed Mac modifier back first (modifier keys
  // themselves do not: Command+Left, Shift, Command+Right stays a translated selection)
  const bool isModifierKey = id >= kKeyShift_L && id <= kKeyHyper_R;
  if (!isModifierKey && !m_textEditSuppressed.empty())
    restoreSuppressedModifiers();
  KeyState::fakeKeyDown(id, mask, button, lang);
}

bool EiKeyState::fakeKeyRepeat(
    KeyID id, KeyModifierMask mask, std::int32_t count, KeyButton button, const std::string &lang
)
{
  if (m_uhid && m_uhid->isDown(macVirtualKey(button)))
    return true; // the kernel repeats held keys
  if (m_textEditButtons.count(button)) {
    if (const auto *seq = textEditSequence(id, mask)) {
      for (std::int32_t i = 0; i < count; i++)
        sendTextEdit(*seq, mask);
    }
    return true;
  }
  return KeyState::fakeKeyRepeat(id, mask, count, button, lang);
}

bool EiKeyState::fakeKeyUp(KeyButton button)
{
  if (m_uhid && m_uhid->isDown(macVirtualKey(button)))
    return m_uhid->release(macVirtualKey(button));
  if (m_textEditButtons.erase(button))
    return true;
  return KeyState::fakeKeyUp(button);
}

} // namespace deskflow
