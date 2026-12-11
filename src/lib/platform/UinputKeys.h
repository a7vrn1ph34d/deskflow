/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <cstdint>

namespace deskflow {

//! fork: a kernel keyboard ("Deskflow Keys") for the keys the uhid Apple
//! keyboard cannot send.
//!
//! UhidKeyboard sends keys by their Mac position; keys without one
//! (brightness, volume, mute, media keys and the like, mapped through the
//! xkb keymap by KeyState) went to the libei keyboard of the remote desktop
//! session. Without a session they need a device of their own: this uinput
//! keyboard takes the same evdev codes. No autorepeat (the compositor repeats).
class UinputKeys
{
public:
  UinputKeys();
  ~UinputKeys();
  UinputKeys(const UinputKeys &) = delete;
  UinputKeys &operator=(const UinputKeys &) = delete;

  bool isAvailable() const
  {
    return m_created;
  }
  //! press or release evdev key \p code
  bool key(uint32_t code, bool down) const;

private:
  int m_fd = -1;
  bool m_created = false;
};

} // namespace deskflow
