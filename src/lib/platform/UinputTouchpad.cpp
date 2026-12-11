/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "platform/UinputTouchpad.h"

#include "base/Log.h"
#include "common/Settings.h"
#include "deskflow/TouchFrame.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <unistd.h>

namespace deskflow {

// positions are sent to the kernel in 1/100 mm, so the resolution is 100 units per mm
static const int32_t s_unitsPerMm = 100;
// the virtual pad is this many times the server's trackpad (room for scaled gestures)
static const int s_padScale = 3;

// /dev/uinput fds opened by openBeforeDroppingPrivileges (or -1): one for the
// virtual touchpad, one for the activity device (UinputActivity), one for the
// lock screen pointer (UinputPointer), one for the special keys (UinputKeys)
static int s_preopenedFds[4] = {-1, -1, -1, -1};
static int s_preopenErrno = 0;

bool isTestClient()
{
  const char *value = getenv("DESKFLOW_TEST_DEVICES");
  return value && strcmp(value, "1") == 0;
}

std::string virtualDeviceName(const char *base)
{
  return isTestClient() ? std::string(base) + " (deskflow-test)" : std::string(base);
}

int takeUinputFd()
{
  for (int &fd : s_preopenedFds) {
    if (fd >= 0) {
      const int taken = fd;
      fd = -1;
      return taken;
    }
  }
  const int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0 && s_preopenErrno != 0) {
    errno = s_preopenErrno;
  }
  return fd;
}

void UinputTouchpad::openBeforeDroppingPrivileges()
{
  const gid_t gid = getgid();
  if (getegid() == gid) {
    return; // not setgid: open normally later
  }
  for (int &fd : s_preopenedFds) {
    fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    s_preopenErrno = fd < 0 ? errno : 0;
  }
  // drop the setgid group for good, then allow /proc access again (changing
  // credentials clears the dumpable flag)
  if (setresgid(gid, gid, gid) != 0) {
    abort();
  }
  prctl(PR_SET_DUMPABLE, 1, 0, 0, 0);
}

UinputTouchpad::UinputTouchpad()
{
  m_fd = takeUinputFd();
  const auto scale = [](const QString &key) { return std::clamp(Settings::value(key).toDouble(), 0.1, 10.0); };
  m_scrollScale = scale(Settings::Client::TouchScrollScale);
  m_swipeScale = scale(Settings::Client::TouchSwipeScale);
  m_pinchScale = scale(Settings::Client::TouchPinchScale);
  LOG_INFO(
      "trackpad gesture scales: scroll %.2f, swipe %.2f, pinch %.2f", m_scrollScale, m_swipeScale, m_pinchScale
  );
  if (m_fd < 0) {
    LOG_INFO("trackpad gestures unavailable: cannot open /dev/uinput: %s", strerror(errno));
    return;
  }
  LOG_INFO("trackpad gestures available (virtual touchpad via /dev/uinput)");
  // create the device now with the size seen last time: created on the first
  // frame, the compositor was still adding it while that first gesture went
  // by, so the first zoom or swipe after a restart did nothing
  const auto saved = Settings::value(Settings::Client::TouchpadSize);
  const auto size = saved.typeId() == QMetaType::QStringList ? saved.toStringList() : saved.toString().split(',');
  const auto w = size.size() == 2 ? size[0].toUInt() : 0;
  const auto h = size.size() == 2 ? size[1].toUInt() : 0;
  if (w > 0 && w <= 0xffff && h > 0 && h <= 0xffff) {
    create(static_cast<uint16_t>(w), static_cast<uint16_t>(h));
  } else {
    LOG_INFO("virtual touchpad: no saved size yet (\"%s\"), created on the first gesture", qPrintable(size.join(',')));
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
  const int32_t padW = widthMm100 * s_padScale;
  const int32_t padH = heightMm100 * s_padScale;
  ok = ok && absSetup(ABS_X, padW, s_unitsPerMm) && absSetup(ABS_Y, padH, s_unitsPerMm) &&
       absSetup(ABS_MT_SLOT, touch::kMaxFingers - 1, 0) && absSetup(ABS_MT_TRACKING_ID, 65535, 0) &&
       absSetup(ABS_MT_POSITION_X, padW, s_unitsPerMm) && absSetup(ABS_MT_POSITION_Y, padH, s_unitsPerMm);

  uinput_setup setup{};
  setup.id.bustype = BUS_VIRTUAL;
  setup.id.vendor = 0;
  setup.id.product = 0;
  setup.id.version = 1;
  strncpy(setup.name, virtualDeviceName("Deskflow Virtual Touchpad").c_str(), UINPUT_MAX_NAME_SIZE - 1);
  ok = ok && check(ioctl(m_fd, UI_DEV_SETUP, &setup), "UI_DEV_SETUP") && check(ioctl(m_fd, UI_DEV_CREATE), "UI_DEV_CREATE");
  if (!ok) {
    return false;
  }

  m_created = true;
  m_widthMm100 = widthMm100;
  m_heightMm100 = heightMm100;
  Settings::setValue(Settings::Client::TouchpadSize, QStringLiteral("%1,%2").arg(widthMm100).arg(heightMm100));
  m_trackingId.fill(-1);
  m_lastCount = 0;
  m_gestureMask = 0;
  LOG_INFO(
      "virtual touchpad created, %.1f x %.1f mm (server trackpad x%d)", padW / 100.0, padH / 100.0, s_padScale
  );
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

  // input positions in mm on the server's trackpad
  const double inW = m_widthMm100 / 100.0;
  const double inH = m_heightMm100 / 100.0;
  std::array<bool, touch::kMaxFingers> down{};
  std::array<double, touch::kMaxFingers> ix{};
  std::array<double, touch::kMaxFingers> iy{};
  uint32_t mask = 0;
  int n = 0;
  for (const auto packed : fingers) {
    uint32_t slot = 0;
    double x = 0;
    double y = 0;
    touch::unpack(packed, slot, x, y);
    if (slot >= touch::kMaxFingers || down[slot]) {
      continue;
    }
    down[slot] = true;
    ix[slot] = x * inW;
    iy[slot] = y * inH;
    mask |= 1u << slot;
    ++n;
  }

  // centroid and mean distance from it (finger spread)
  double cx = 0;
  double cy = 0;
  for (int s = 0; s < touch::kMaxFingers; ++s) {
    if (down[s]) {
      cx += ix[s] / n;
      cy += iy[s] / n;
    }
  }
  double spread = 0;
  for (int s = 0; s < touch::kMaxFingers; ++s) {
    if (down[s]) {
      spread += std::hypot(ix[s] - cx, iy[s] - cy) / n;
    }
  }

  // Shape the gesture: two-finger movement (scrolling) and 3+ finger movement
  // (swipes) are scaled separately, and a change in spread (pinch) is
  // amplified. libinput has no speed settings for these, and GNOME none either.
  if (n > 0 && mask != m_gestureMask) {
    if (m_gestureMask == 0) {
      // new gesture: centre it on the (larger) virtual pad
      m_offsetX = inW * s_padScale / 2 - cx;
      m_offsetY = inH * s_padScale / 2 - cy;
    } else {
      // fingers added/removed: continue from where the output centroid is
      m_offsetX = m_lastOutCx - m_lastInCx;
      m_offsetY = m_lastOutCy - m_lastInCy;
    }
    m_startCx = cx;
    m_startCy = cy;
    m_startSpread = spread;
    m_gestureMask = mask;
  } else if (n == 0) {
    m_gestureMask = 0;
  }
  const double move = n >= 3 ? m_swipeScale : m_scrollScale;
  const double outCx = m_startCx + m_offsetX + (cx - m_startCx) * move;
  const double outCy = m_startCy + m_offsetY + (cy - m_startCy) * move;
  double spreadFactor = 1.0;
  if (m_startSpread > 1.0 && spread > 0.1) {
    spreadFactor = std::pow(spread / m_startSpread, m_pinchScale - 1.0);
  }
  m_lastInCx = cx;
  m_lastInCy = cy;
  m_lastOutCx = outCx;
  m_lastOutCy = outCy;

  const double padW = inW * s_padScale;
  const double padH = inH * s_padScale;
  std::array<int32_t, touch::kMaxFingers> px{};
  std::array<int32_t, touch::kMaxFingers> py{};
  for (int s = 0; s < touch::kMaxFingers; ++s) {
    if (down[s]) {
      const double ox = std::clamp(outCx + (ix[s] - cx) * spreadFactor, 0.0, padW);
      const double oy = std::clamp(outCy + (iy[s] - cy) * spreadFactor, 0.0, padH);
      px[s] = static_cast<int32_t>(ox * s_unitsPerMm);
      py[s] = static_cast<int32_t>(oy * s_unitsPerMm);
    }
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
