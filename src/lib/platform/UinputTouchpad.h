/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <string>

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
//! fork: a /dev/uinput fd. deskflow-core is setgid uinput and drops the group
//! at startup, so the fds are opened before that (openBeforeDroppingPrivileges);
//! each call hands out one of them, then falls back to a plain open().
int takeUinputFd();

//! fork: the name for a virtual input device. With DESKFLOW_TEST_DEVICES=1 in
//! the environment it ends in " (deskflow-test)": the HomeLab package tells
//! libinput to ignore such devices, so a test client's keys and pointer reach
//! the kernel (where a test reads them) but not the desktop.
std::string virtualDeviceName(const char *base);
//! fork: true when DESKFLOW_TEST_DEVICES=1 (test client: no clipboard either)
bool isTestClient();

class UinputTouchpad
{
public:
  UinputTouchpad();

  //! Call first thing in main(). If the program runs setgid (deskflow-core is
  //! setgid uinput on intel-macbook-pro), open /dev/uinput with that group, then
  //! drop the group and make the process dumpable again. A setgid process's
  //! /proc entries belong to root, and xdg-desktop-portal refuses it ("Unable
  //! to open /proc/<pid>/root"), so the remote desktop session would fail.
  static void openBeforeDroppingPrivileges();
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

  // gesture shaping (see frame()): settings, and the state of the current
  // finger set. Positions here are in mm; the virtual pad is s_padScale times
  // the server's trackpad so scaled gestures have room, and each gesture is
  // centred on it (away from libinput's palm edge zones).
  double m_scrollScale = 1.0;
  double m_swipeScale = 1.0;
  double m_pinchScale = 1.0;
  uint32_t m_gestureMask = 0;
  double m_startCx = 0;
  double m_startCy = 0;
  double m_startSpread = 0;
  double m_offsetX = 0;
  double m_offsetY = 0;
  double m_lastOutCx = 0;
  double m_lastOutCy = 0;
  double m_lastInCx = 0;
  double m_lastInCy = 0;
};

} // namespace deskflow
