/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "platform/UinputActivity.h"

#include "base/Log.h"
#include "platform/UinputTouchpad.h" // takeUinputFd

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace deskflow {

// GNOME's shortest idle delay is one minute; a pulse every 10 s while input
// arrives keeps the idle time near zero at a negligible cost
static const auto s_interval = std::chrono::seconds(10);

UinputActivity::UinputActivity() : m_fd(takeUinputFd())
{
  if (m_fd < 0) {
    LOG_WARN("activity device unavailable (cannot open /dev/uinput: %s): GNOME may blank the screen while in use", strerror(errno));
    return;
  }
  bool ok = ioctl(m_fd, UI_SET_EVBIT, EV_SYN) == 0 && ioctl(m_fd, UI_SET_EVBIT, EV_KEY) == 0 &&
            ioctl(m_fd, UI_SET_KEYBIT, BTN_LEFT) == 0 && ioctl(m_fd, UI_SET_EVBIT, EV_REL) == 0 &&
            ioctl(m_fd, UI_SET_RELBIT, REL_X) == 0 && ioctl(m_fd, UI_SET_RELBIT, REL_Y) == 0;
  uinput_setup setup{};
  setup.id.bustype = BUS_VIRTUAL;
  setup.id.version = 1;
  strncpy(setup.name, virtualDeviceName("Deskflow Activity").c_str(), UINPUT_MAX_NAME_SIZE - 1);
  ok = ok && ioctl(m_fd, UI_DEV_SETUP, &setup) == 0 && ioctl(m_fd, UI_DEV_CREATE) == 0;
  if (!ok) {
    LOG_WARN("activity device unavailable: %s", strerror(errno));
    return;
  }
  m_created = true;
  LOG_INFO("activity device created: GNOME counts relayed input as user activity");
}

UinputActivity::~UinputActivity()
{
  if (m_created) {
    ioctl(m_fd, UI_DEV_DESTROY);
  }
  if (m_fd >= 0) {
    close(m_fd);
  }
}

bool UinputActivity::write(int type, int code, int value) const
{
  input_event ev{};
  ev.type = static_cast<uint16_t>(type);
  ev.code = static_cast<uint16_t>(code);
  ev.value = value;
  return ::write(m_fd, &ev, sizeof(ev)) == static_cast<ssize_t>(sizeof(ev));
}

void UinputActivity::pulse()
{
  if (!m_created) {
    return;
  }
  m_last = std::chrono::steady_clock::now();
  // one unit right and back, separate frames so libinput reports both
  const bool ok = write(EV_REL, REL_X, 1) && write(EV_SYN, SYN_REPORT, 0) && write(EV_REL, REL_X, -1) &&
                  write(EV_SYN, SYN_REPORT, 0);
  if (!ok) {
    LOG_WARN("activity pulse failed: %s", strerror(errno));
  }
}

void UinputActivity::pulseThrottled()
{
  if (std::chrono::steady_clock::now() - m_last >= s_interval) {
    pulse();
  }
}

} // namespace deskflow
