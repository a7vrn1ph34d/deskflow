/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

// fork (2026-12-14): keys posted by a program that stand for a mouse button
// on the client. Logi Options+ posts Command+Left/Right for its back/forward
// buttons; on Linux back/forward are mouse buttons 4/5.
//
// The whole click is sent on the key press. The key release cannot be used
// for the button release: it is judged by its own flags, which need not show
// Command any more, so the client used to get a button press and never a
// release (and Chrome goes back on the release). The release and any
// auto-repeat of such a key are swallowed instead of reaching the client as
// an arrow key.
//
// No CGEvent here, so the unit tests can include it.

#include <cstdint>
#include <mutex>
#include <set>

namespace deskflow::osx {

// CGEventFlags modifier bits (kCGEventFlagMaskShift, ...Control, ...Alternate, ...Command)
inline constexpr uint64_t kSyntheticShift = 0x00020000;
inline constexpr uint64_t kSyntheticControl = 0x00040000;
inline constexpr uint64_t kSyntheticAlternate = 0x00080000;
inline constexpr uint64_t kSyntheticCommand = 0x00100000;
inline constexpr uint64_t kSyntheticModifiers =
    kSyntheticShift | kSyntheticControl | kSyntheticAlternate | kSyntheticCommand;

// virtual key codes (kVK_LeftArrow, kVK_RightArrow)
inline constexpr int64_t kSyntheticLeftArrow = 0x7B;
inline constexpr int64_t kSyntheticRightArrow = 0x7C;

//! The mouse button (macOS numbering: 4 back, 5 forward) that the press of a
//! posted key stands for, or 0 when it stays a key.
/*!
\p modifiers are the modifiers in effect for the key (CGEventFlags bits).
Only Command+Left/Right from Logi Options+ become buttons: from any other
program (Keyboard Maestro, a test tool...) they stay keys, since
Command+Left/Right is line start/end in text.
*/
inline uint16_t syntheticKeyButton(uint64_t modifiers, int64_t keycode, bool fromOptionsPlus)
{
  if (!fromOptionsPlus || (modifiers & kSyntheticModifiers) != kSyntheticCommand) {
    return 0;
  }
  if (keycode == kSyntheticLeftArrow) {
    return 4;
  }
  if (keycode == kSyntheticRightArrow) {
    return 5;
  }
  return 0;
}

enum class SyntheticKeyAction
{
  Key,    //!< an ordinary key: send it to the client
  Click,  //!< send a full click (press and release) of the button
  Swallow //!< release or auto-repeat of a key that was sent as a click: send nothing
};

//! Remembers which posted keys went to the client as a click, so that their
//! auto-repeats and release are swallowed.
/*!
Used from the event tap thread (onKey) and the event loop thread (clear).
*/
class SyntheticButtonKeys
{
public:
  //! \p button is syntheticKeyButton() for this event; only a press that is
  //! not an auto-repeat is ever turned into a click.
  SyntheticKeyAction onKey(bool down, bool repeat, int64_t keycode, uint16_t button)
  {
    std::scoped_lock lock{m_mutex};
    if (down && !repeat) {
      if (button != 0) {
        m_keys.insert(keycode);
        return SyntheticKeyAction::Click;
      }
      // pressed anew as an ordinary key: its release belongs to this press
      m_keys.erase(keycode);
      return SyntheticKeyAction::Key;
    }
    if (m_keys.contains(keycode)) {
      if (!down) {
        m_keys.erase(keycode);
      }
      return SyntheticKeyAction::Swallow;
    }
    return SyntheticKeyAction::Key;
  }

  //! Forget all keys (the cursor left the client: their releases go to macOS).
  void clear()
  {
    std::scoped_lock lock{m_mutex};
    m_keys.clear();
  }

  bool empty() const
  {
    std::scoped_lock lock{m_mutex};
    return m_keys.empty();
  }

private:
  mutable std::mutex m_mutex;
  std::set<int64_t> m_keys;
};

} // namespace deskflow::osx
