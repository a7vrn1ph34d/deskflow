/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "platform/UinputTouchpad.h"

#include "base/Log.h"
#include "deskflow/TouchFrame.h"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace deskflow {

// positions are sent to the kernel in 1/100 mm, so the resolution is 100 units per mm
static const int32_t s_unitsPerMm = 100;

UinputTouchpad::UinputTouchpad()
{
  m_fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
  if (m_fd < 0) {
    LOG_INFO("trackpad gestures unavailable: cannot open /dev/uinput: %s", strerror(errno));
  } else {
    LOG_INFO("trackpad gestures available (virtual touchpad via /dev/uinput)");
  }
}

UinputTouchpad::~UinputTouchpad()
{
  destroy();
  if (m_fd >= 0) {
    close(m_fd);
  }
}

void UinputTouchpad::emit(uint16_t type, uint16_t code, int32_t value) const
{
  input_event ev{};
  ev.type = type;
  ev.code = code;
  ev.value = value;
  if (write(m_fd, &ev, sizeof(ev)) != static_cast<ssize_t>(sizeof(ev))) {
    LOG_DEBUG("uinput write failed: %s", strerror(errno));
  }
}

bool UinputTouchpad::create(uint16_t widthMm100, uint16_t heightMm100)
{
  destroy();
  if (m_fd < 0 || widthMm100 == 0 || heightMm100 == 0) {
    return false;
  }

  const auto check = [](int rc, const char *what) {
    if (rc < 0) {
      LOG_WARN("uinput %s failed: %s", what, strerror(errno));
      return false;
    }
    return true;
  };

  bool ok = check(ioctl(m_fd, UI_SET_EVBIT, EV_SYN), "EV_SYN") && check(ioctl(m_fd, UI_SET_EVBIT, EV_KEY), "EV_KEY") &&
            check(ioctl(m_fd, UI_SET_EVBIT, EV_ABS), "EV_ABS");
  for (int key : {BTN_LEFT, BTN_TOUCH, BTN_TOOL_FINGER, BTN_TOOL_DOUBLETAP, BTN_TOOL_TRIPLETAP, BTN_TOOL_QUADTAP,
                  BTN_TOOL_QUINTTAP}) {
    ok = ok && check(ioctl(m_fd, UI_SET_KEYBIT, key), "UI_SET_KEYBIT");
  }
  ok = ok && check(ioctl(m_fd, UI_SET_PROPBIT, INPUT_PROP_POINTER), "INPUT_PROP_POINTER") &&
       check(ioctl(m_fd, UI_SET_PROPBIT, INPUT_PROP_BUTTONPAD), "INPUT_PROP_BUTTONPAD");

  const auto absSetup = [&](uint16_t code, int32_t max, int32_t resolution) {
    uinput_abs_setup abs{};
    abs.code = code;
    abs.absinfo.minimum = 0;
    abs.absinfo.maximum = max;
    abs.absinfo.resolution = resolution;
    return check(ioctl(m_fd, UI_SET_ABSBIT, code), "UI_SET_ABSBIT") && check(ioctl(m_fd, UI_ABS_SETUP, &abs), "UI_ABS_SETUP");
  };
  ok = ok && absSetup(ABS_X, widthMm100, s_unitsPerMm) && absSetup(ABS_Y, heightMm100, s_unitsPerMm) &&
       absSetup(ABS_MT_SLOT, touch::kMaxFingers - 1, 0) && absSetup(ABS_MT_TRACKING_ID, 65535, 0) &&
       absSetup(ABS_MT_POSITION_X, widthMm100, s_unitsPerMm) && absSetup(ABS_MT_POSITION_Y, heightMm100, s_unitsPerMm);

  uinput_setup setup{};
  setup.id.bustype = BUS_VIRTUAL;
  setup.id.vendor = 0;
  setup.id.product = 0;
  setup.id.version = 1;
  strncpy(setup.name, "Deskflow Virtual Touchpad", UINPUT_MAX_NAME_SIZE - 1);
  ok = ok && check(ioctl(m_fd, UI_DEV_SETUP, &setup), "UI_DEV_SETUP") && check(ioctl(m_fd, UI_DEV_CREATE), "UI_DEV_CREATE");
  if (!ok) {
    return false;
  }

  m_created = true;
  m_widthMm100 = widthMm100;
  m_heightMm100 = heightMm100;
  m_trackingId.fill(-1);
  m_lastCount = 0;
  LOG_INFO("virtual touchpad created, %.1f x %.1f mm", widthMm100 / 100.0, heightMm100 / 100.0);
  return true;
}

void UinputTouchpad::destroy()
{
  if (m_created) {
    ioctl(m_fd, UI_DEV_DESTROY);
    m_created = false;
  }
}

void UinputTouchpad::frame(uint16_t widthMm100, uint16_t heightMm100, const std::vector<uint32_t> &fingers)
{
  if (m_fd < 0) {
    return;
  }
  if (fingers.empty() && !m_created) {
    return;
  }
  if (!fingers.empty() && (!m_created || widthMm100 != m_widthMm100 || heightMm100 != m_heightMm100)) {
    if (!create(widthMm100, heightMm100)) {
      return;
    }
  }

  std::array<bool, touch::kMaxFingers> down{};
  std::array<int32_t, touch::kMaxFingers> px{};
  std::array<int32_t, touch::kMaxFingers> py{};
  for (const auto packed : fingers) {
    uint32_t slot = 0;
    double x = 0;
    double y = 0;
    touch::unpack(packed, slot, x, y);
    if (slot >= touch::kMaxFingers) {
      continue;
    }
    down[slot] = true;
    px[slot] = static_cast<int32_t>(x * m_widthMm100);
    py[slot] = static_cast<int32_t>(y * m_heightMm100);
  }

  int count = 0;
  int first = -1;
  for (int slot = 0; slot < touch::kMaxFingers; ++slot) {
    if (down[slot]) {
      ++count;
      if (first < 0) {
        first = slot;
      }
      emit(EV_ABS, ABS_MT_SLOT, slot);
      if (m_trackingId[slot] < 0) {
        m_trackingId[slot] = m_nextTrackingId;
        m_nextTrackingId = (m_nextTrackingId % 65535) + 1;
        emit(EV_ABS, ABS_MT_TRACKING_ID, m_trackingId[slot]);
      }
      emit(EV_ABS, ABS_MT_POSITION_X, px[slot]);
      emit(EV_ABS, ABS_MT_POSITION_Y, py[slot]);
    } else if (m_trackingId[slot] >= 0) {
      emit(EV_ABS, ABS_MT_SLOT, slot);
      emit(EV_ABS, ABS_MT_TRACKING_ID, -1);
      m_trackingId[slot] = -1;
    }
  }

  if (count != m_lastCount) {
    emit(EV_KEY, BTN_TOUCH, count > 0 ? 1 : 0);
    emit(EV_KEY, BTN_TOOL_FINGER, count == 1 ? 1 : 0);
    emit(EV_KEY, BTN_TOOL_DOUBLETAP, count == 2 ? 1 : 0);
    emit(EV_KEY, BTN_TOOL_TRIPLETAP, count == 3 ? 1 : 0);
    emit(EV_KEY, BTN_TOOL_QUADTAP, count == 4 ? 1 : 0);
    emit(EV_KEY, BTN_TOOL_QUINTTAP, count >= 5 ? 1 : 0);
    m_lastCount = count;
  }
  if (first >= 0) {
    emit(EV_ABS, ABS_X, px[first]);
    emit(EV_ABS, ABS_Y, py[first]);
  }
  emit(EV_SYN, SYN_REPORT, 0);
}

} // namespace deskflow
