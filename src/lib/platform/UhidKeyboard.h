/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <array>
#include <cstdint>

namespace deskflow {

/**
 * fork: the macOS server's keyboard as a virtual Apple keyboard (Linux uhid).
 *
 * Keys from the server are replayed by physical position as HID reports in the format of the Apple
 * built-in keyboard (report 1: modifier bits, 6 key slots), on a HID device of its own. They then
 * take exactly the path of the client machine's own keyboard: kernel HID layer (where HID-BPF
 * programs can rewrite them), input layer with the kernel's key repeat, xkb, input method. Mac
 * keyboard rules (text editing keys and the like) are then written once, for both keyboards,
 * instead of once in the kernel and once here (see the HomeLab design "keyboard-architecture").
 *
 * The bus is BUS_VIRTUAL so hid-apple does not bind (it would turn F1-F12 into media keys); the
 * name has no "Internal Keyboard", so the Touch Bar driver ignores it.
 *
 * Needs /dev/uhid. On intel-macbook-pro it belongs to the uinput group, and only deskflow-core is
 * setgid uinput (HomeLab homelab-intel-mbp package): preopen() must run before that group is
 * dropped (UinputTouchpad::openBeforeDroppingPrivileges).
 *
 * Off unless the client setting client/uhidKeyboard is true; then EiKeyState hands key events here.
 */
class UhidKeyboard
{
public:
  //! Call in main() before the setgid group is dropped. Opens /dev/uhid if the setting is on.
  static void preopen();

  UhidKeyboard();
  ~UhidKeyboard();
  UhidKeyboard(const UhidKeyboard &) = delete;
  UhidKeyboard &operator=(const UhidKeyboard &) = delete;

  bool isAvailable() const
  {
    return m_created;
  }

  //! The HID keyboard usage for a macOS virtual key code (kVK_*), or 0 if there is none.
  static std::uint8_t usageForMacKey(std::uint32_t macVirtualKey);

  //! Press or release by macOS virtual key code. False if the key has no HID usage (caller falls back).
  bool press(std::uint32_t macVirtualKey);
  bool release(std::uint32_t macVirtualKey);
  //! true if this device is holding the key
  bool isDown(std::uint32_t macVirtualKey) const;
  void releaseAll();

  //! The 10-byte input report for a state (exposed for tests).
  static std::array<std::uint8_t, 10> report(std::uint8_t modifiers, const std::array<std::uint8_t, 6> &keys);

private:
  bool send();
  void drain();

  int m_fd = -1;
  bool m_created = false;
  std::uint8_t m_modifiers = 0;
  std::array<std::uint8_t, 6> m_keys{};
};

} // namespace deskflow
