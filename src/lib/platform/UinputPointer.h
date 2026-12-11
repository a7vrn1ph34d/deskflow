/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <cstdint>

namespace deskflow {

/*!
fork: a kernel absolute pointer (uinput) for the relayed mouse. Used by
default (setting client/kernelPointer) and whenever there is no libei pointer:
GNOME closes remote desktop sessions while the screen is locked, and the
remote desktop session shows a screen sharing indicator, so the relayed
mouse, like the relayed keyboard (UhidKeyboard), is a kernel device.

Positions are in the computer's logical coordinates (the shape the libei
devices reported last); libinput treats the device like a VM tablet and maps
it onto the whole desktop. Buttons and the wheel are plain evdev events.

Uses one of the /dev/uinput fds opened before deskflow-core drops its setgid
group (see UinputTouchpad::openBeforeDroppingPrivileges).
*/
class UinputPointer
{
public:
  UinputPointer();
  ~UinputPointer();
  UinputPointer(const UinputPointer &) = delete;
  UinputPointer &operator=(const UinputPointer &) = delete;

  bool isAvailable() const
  {
    return m_fd >= 0;
  }

  //! Move to \p x, \p y inside a desktop of \p width x \p height starting at \p originX, \p originY
  void moveTo(int32_t x, int32_t y, int32_t originX, int32_t originY, int32_t width, int32_t height);
  //! \p code is an evdev button code (BTN_LEFT ...)
  void button(uint16_t code, bool press);
  //! Wheel in 1/120 notches; positive \p y scrolls up, positive \p x right; fractions add up
  void wheel(double x, double y);

private:
  bool ensureCreated(int32_t width, int32_t height);
  void destroy();
  bool emit(uint16_t type, uint16_t code, int32_t value) const;

  int m_fd = -1;
  bool m_created = false;
  int32_t m_width = 0;
  int32_t m_height = 0;
  int32_t m_wheelX = 0;
  int32_t m_wheelY = 0;
  double m_hiResX = 0.0;
  double m_hiResY = 0.0;
};

} // namespace deskflow
