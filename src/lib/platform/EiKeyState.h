/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2024 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2022 Red Hat, Inc.
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "deskflow/KeyState.h"
#include "platform/EiComputer.h"
#include "platform/TextEditKeys.h"
#include "platform/UhidKeyboard.h"

#include <memory>

#include <cstdint>
#include <initializer_list>
#include <set>
#include <string>
#include <vector>

#include <xkbcommon/xkbcommon.h>

struct xkb_context;
struct xkb_keymap;
struct xkb_state;

namespace deskflow {

/// A key state for Ei
class EiKeyState : public KeyState
{
public:
  EiKeyState(EiComputer *computer, IEventQueue *events);
  ~EiKeyState() override;

  void init(int fd, std::size_t len);
  void initDefaultKeymap();

  // IKeyState overrides
  bool fakeCtrlAltDel() override;
  KeyModifierMask pollActiveModifiers() const override;
  std::int32_t pollActiveGroup() const override;
  void pollPressedKeys(KeyButtonSet &pressedKeys) const override;
  KeyID mapKeyFromKeyval(std::uint32_t keyval) const;
  void updateXkbState(std::uint32_t keyval, bool isPressed);
  void updateLockedModifiers(xkb_mod_mask_t lockedMods);
  void clearStaleModifiers() override;

  // fork: macOS text editing keys (Control+A = line start...), see TextEditKeys
  void fakeKeyDown(KeyID id, KeyModifierMask mask, KeyButton button, const std::string &lang) override;
  bool fakeKeyRepeat(KeyID id, KeyModifierMask mask, std::int32_t count, KeyButton button, const std::string &lang)
      override;
  bool fakeKeyUp(KeyButton button) override;
  void fakeAllKeysUp() override;

protected:
  // KeyState overrides
  void getKeyMap(KeyMap &keyMap) override;
  void fakeKey(const Keystroke &keystroke) override;

private:
  std::uint32_t convertModMask(xkb_mod_mask_t xkbModMaskIn, bool mapMod2ToNumLock = false) const;
  void assignGeneratedModifiers(std::uint32_t keycode, KeyMap::KeyItem &item);

  // fork: text editing keys
  const TextEditKeys::Sequence *textEditSequence(KeyID id, KeyModifierMask mask);
  void sendTextEdit(const TextEditKeys::Sequence &seq, KeyModifierMask mask);
  std::uint32_t evdevCodeForKeysym(std::uint32_t keysym) const;
  std::vector<std::uint32_t> heldKeysProducing(std::initializer_list<std::uint32_t> keysyms) const;
  void restoreSuppressedModifiers();
  bool focusIsTerminal();
  TextEditKeys m_textEditKeys;
  std::string m_textEditPath;
  long long m_textEditStamp = -1;
  std::set<KeyButton> m_textEditButtons;
  bool m_textEditFocusWarned = false;

  // fork: keys by physical position on a virtual Apple keyboard (client/uhidKeyboard), see UhidKeyboard
  std::unique_ptr<UhidKeyboard> m_uhid;
  std::set<std::uint32_t> m_textEditSuppressed; // Mac modifiers released by a translation, still held on the Mac

  EiComputer *m_computer = nullptr;

  xkb_context *m_xkb = nullptr;
  xkb_keymap *m_xkbKeymap = nullptr;
  xkb_state *m_xkbState = nullptr;
};

} // namespace deskflow
