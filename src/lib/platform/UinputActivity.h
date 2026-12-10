/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <chrono>

namespace deskflow {

//! fork: tells GNOME the user is active while input comes from the server.
//!
//! Input injected through libei (RemoteDesktop portal) does not count as user
//! activity in mutter: the idle time keeps growing, the screen dims and blanks
//! while the user works through Deskflow, and moving the server's mouse onto
//! a blanked screen does not wake it. mutter's IdleMonitor.ResetIdletime is
//! test-only (MUTTER_DEBUG_RESET_IDLETIME), and an idle inhibitor would keep the
//! screen on while the cursor merely sits here. Real input does reset the idle
//! time, so this is a tiny uinput mouse ("Deskflow Activity") that moves one
//! unit right and back: no net pointer motion, but GNOME wakes up and restarts
//! its idle countdown exactly as for a local mouse.
class UinputActivity
{
public:
  UinputActivity();
  ~UinputActivity();
  UinputActivity(const UinputActivity &) = delete;
  UinputActivity &operator=(const UinputActivity &) = delete;

  //! report activity now (entering the screen)
  void pulse();
  //! report activity, at most once per interval (every injected event)
  void pulseThrottled();

private:
  bool write(int type, int code, int value) const;

  int m_fd = -1;
  bool m_created = false;
  std::chrono::steady_clock::time_point m_last{};
};

} // namespace deskflow
