/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "platform/UinputKeys.h"

#include "base/Log.h"
#include "platform/UinputTouchpad.h" // takeUinputFd

#include <cerrno>
#include <cstring>
#include <linux/input.h>
#include <linux/uinput.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace deskflow {

namespace {
// keyboard keys only: the BTN_* ranges would make udev also call it a mouse
// or a joystick
bool isKeyboardKey(int code)
{
  return (code >= KEY_ESC && code < BTN_MISC) || (code >= KEY_OK && code < BTN_DPAD_UP) ||
         (code > BTN_DPAD_RIGHT && code < BTN_TRIGGER_HAPPY);
}
} // namespace

UinputKeys::UinputKeys() : m_fd(takeUinputFd())
{
  if (m_fd < 0) {
    LOG_WARN("special keys device unavailable (cannot open /dev/uinput: %s)", strerror(errno));
    return;
  }
  bool ok = ioctl(m_fd, UI_SET_EVBIT, EV_SYN) == 0 && ioctl(m_fd, UI_SET_EVBIT, EV_KEY) == 0;
  for (int code = KEY_ESC; ok && code < KEY_MAX; ++code)
    if (isKeyboardKey(code))
      ok = ioctl(m_fd, UI_SET_KEYBIT, code) == 0;
  uinput_setup setup{};
  setup.id.bustype = BUS_VIRTUAL;
  setup.id.version = 1;
  strncpy(setup.name, virtualDeviceName("Deskflow Keys").c_str(), UINPUT_MAX_NAME_SIZE - 1);
  ok = ok && ioctl(m_fd, UI_DEV_SETUP, &setup) == 0 && ioctl(m_fd, UI_DEV_CREATE) == 0;
  if (!ok) {
    LOG_WARN("special keys device unavailable: %s", strerror(errno));
    return;
  }
  m_created = true;
  LOG_INFO("special keys device created (uinput): brightness, volume and other keys the Apple keyboard lacks");
}

UinputKeys::~UinputKeys()
{
  if (m_created)
    ioctl(m_fd, UI_DEV_DESTROY);
  if (m_fd >= 0)
    close(m_fd);
}

bool UinputKeys::key(uint32_t code, bool down) const
{
  if (!m_created || !isKeyboardKey(static_cast<int>(code)))
    return false;
  input_event ev[2]{};
  ev[0].type = EV_KEY;
  ev[0].code = static_cast<uint16_t>(code);
  ev[0].value = down ? 1 : 0;
  ev[1].type = EV_SYN;
  ev[1].code = SYN_REPORT;
  const bool ok = ::write(m_fd, ev, sizeof(ev)) == static_cast<ssize_t>(sizeof(ev));
  if (!ok)
    LOG_WARN("special key %u failed: %s", code, strerror(errno));
  return ok;
}

} // namespace deskflow
