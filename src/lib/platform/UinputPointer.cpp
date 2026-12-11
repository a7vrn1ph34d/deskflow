/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "platform/UinputPointer.h"

#include "base/Log.h"
#include "platform/UinputTouchpad.h" // takeUinputFd

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <linux/input.h>
#include <linux/uinput.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace deskflow {

// evdev: one wheel notch is 120 hi-res units
static const int32_t s_notch = 120;

UinputPointer::UinputPointer() : m_fd(takeUinputFd())
{
  if (m_fd < 0) {
    LOG_WARN("lock screen pointer unavailable (cannot open /dev/uinput: %s)", strerror(errno));
  }
}

UinputPointer::~UinputPointer()
{
  destroy();
  if (m_fd >= 0) {
    close(m_fd);
  }
}

void UinputPointer::destroy()
{
  if (m_created) {
    ioctl(m_fd, UI_DEV_DESTROY);
    m_created = false;
  }
}

bool UinputPointer::ensureCreated(int32_t width, int32_t height)
{
  if (m_fd < 0 || width <= 0 || height <= 0) {
    return false;
  }
  if (m_created && width == m_width && height == m_height) {
    return true;
  }
  destroy(); // the desktop size changed: the axis ranges must follow

  bool ok = ioctl(m_fd, UI_SET_EVBIT, EV_SYN) == 0 && ioctl(m_fd, UI_SET_EVBIT, EV_KEY) == 0 &&
            ioctl(m_fd, UI_SET_EVBIT, EV_ABS) == 0 && ioctl(m_fd, UI_SET_EVBIT, EV_REL) == 0;
  for (int key : {BTN_LEFT, BTN_RIGHT, BTN_MIDDLE, BTN_SIDE, BTN_EXTRA}) {
    ok = ok && ioctl(m_fd, UI_SET_KEYBIT, key) == 0;
  }
  for (int rel : {REL_WHEEL, REL_HWHEEL, REL_WHEEL_HI_RES, REL_HWHEEL_HI_RES}) {
    ok = ok && ioctl(m_fd, UI_SET_RELBIT, rel) == 0;
  }
  for (const auto &[code, size] : {std::pair{ABS_X, width}, std::pair{ABS_Y, height}}) {
    uinput_abs_setup abs{};
    abs.code = static_cast<uint16_t>(code);
    abs.absinfo.minimum = 0;
    abs.absinfo.maximum = size - 1;
    ok = ok && ioctl(m_fd, UI_SET_ABSBIT, code) == 0 && ioctl(m_fd, UI_ABS_SETUP, &abs) == 0;
  }
  uinput_setup setup{};
  setup.id.bustype = BUS_VIRTUAL;
  setup.id.version = 1;
  strncpy(setup.name, virtualDeviceName("Deskflow Pointer").c_str(), UINPUT_MAX_NAME_SIZE - 1);
  ok = ok && ioctl(m_fd, UI_DEV_SETUP, &setup) == 0 && ioctl(m_fd, UI_DEV_CREATE) == 0;
  if (!ok) {
    LOG_WARN("lock screen pointer could not be created: %s", strerror(errno));
    return false;
  }
  m_created = true;
  m_width = width;
  m_height = height;
  LOG_INFO("kernel pointer created (uinput, %dx%d)", width, height);
  return true;
}

bool UinputPointer::emit(uint16_t type, uint16_t code, int32_t value) const
{
  input_event ev{};
  ev.type = type;
  ev.code = code;
  ev.value = value;
  return ::write(m_fd, &ev, sizeof(ev)) == static_cast<ssize_t>(sizeof(ev));
}

void UinputPointer::moveTo(int32_t x, int32_t y, int32_t originX, int32_t originY, int32_t width, int32_t height)
{
  if (!ensureCreated(width, height)) {
    return;
  }
  emit(EV_ABS, ABS_X, std::clamp(x - originX, 0, width - 1));
  emit(EV_ABS, ABS_Y, std::clamp(y - originY, 0, height - 1));
  emit(EV_SYN, SYN_REPORT, 0);
}

void UinputPointer::button(uint16_t code, bool press)
{
  if (!m_created) {
    return;
  }
  emit(EV_KEY, code, press ? 1 : 0);
  emit(EV_SYN, SYN_REPORT, 0);
}

void UinputPointer::wheel(double fx, double fy)
{
  if (!m_created) {
    return;
  }
  // keep what is below 1/120 so slow smooth scrolling is not lost
  m_hiResX += fx;
  m_hiResY += fy;
  const auto x = static_cast<int32_t>(m_hiResX);
  const auto y = static_cast<int32_t>(m_hiResY);
  m_hiResX -= x;
  m_hiResY -= y;
  if (x == 0 && y == 0) {
    return;
  }
  // hi-res units as they come, whole notches once they add up (older programs
  // only read the notch events)
  m_wheelX += x;
  m_wheelY += y;
  if (y != 0) {
    emit(EV_REL, REL_WHEEL_HI_RES, y);
  }
  if (x != 0) {
    emit(EV_REL, REL_HWHEEL_HI_RES, x);
  }
  if (const int32_t notches = m_wheelY / s_notch; notches != 0) {
    emit(EV_REL, REL_WHEEL, notches);
    m_wheelY -= notches * s_notch;
  }
  if (const int32_t notches = m_wheelX / s_notch; notches != 0) {
    emit(EV_REL, REL_HWHEEL, notches);
    m_wheelX -= notches * s_notch;
  }
  emit(EV_SYN, SYN_REPORT, 0);
}

} // namespace deskflow
