/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace deskflow {

//! fork: virtual multitouch touchpad (Linux uinput)
/*!
Replays trackpad touch frames from a macOS server (kMsgDTouchFrame) as a
real touchpad, so the compositor (libinput) recognises two-finger scrolling
with touchpad kinetics, pinch, and three/four-finger swipes itself. libei has
no touch-gesture or finger-source scrolling, which is why this does not go
through the portal.

Needs write access to /dev/uinput. On intel-macbook-pro that is granted to
deskflow-core only (setgid uinput, see the HomeLab homelab-intel-mbp package).
The device is created on the first frame, sized like the server's trackpad.
*/
class UinputTouchpad
{
public:
  UinputTouchpad();
  ~UinputTouchpad();
  UinputTouchpad(const UinputTouchpad &) = delete;
  UinputTouchpad &operator=(const UinputTouchpad &) = delete;

  //! true if /dev/uinput could be opened
  bool isAvailable() const
  {
    return m_fd >= 0;
  }

  //! replay one frame (packed fingers, see deskflow/TouchFrame.h); empty lifts all
  void frame(uint16_t widthMm100, uint16_t heightMm100, const std::vector<uint32_t> &fingers);

private:
  bool create(uint16_t widthMm100, uint16_t heightMm100);
  void destroy();
  void emit(uint16_t type, uint16_t code, int32_t value) const;

  int m_fd = -1;
  bool m_created = false;
  uint16_t m_widthMm100 = 0;
  uint16_t m_heightMm100 = 0;
  std::array<int32_t, 5> m_trackingId{-1, -1, -1, -1, -1};
  int32_t m_nextTrackingId = 1;
  int m_lastCount = 0;
};

} // namespace deskflow
