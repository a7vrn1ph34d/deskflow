/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "platform/UhidKeyboard.h"

#include "base/Log.h"
#include "platform/UinputTouchpad.h" // virtualDeviceName

#include <linux/input.h>
#include <linux/uhid.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

namespace deskflow {

namespace {

// /dev/uhid, opened by preopen() while deskflow-core still has its setgid group. Kept for the life
// of the process: a uhid fd can create a device again after UHID_DESTROY.
int s_fd = -1;
int s_preopenErrno = 0;

// The keyboard collection of the Apple T2 built-in keyboard (05ac:027c, interface 2), byte for byte:
// report 1 = modifier bits E0-E7, a reserved byte, 6 key slots (usages 0-0xFF), Eject + 7 bits of
// Apple vendor data (fn); output report 1 = 5 LEDs. The HID-BPF program recognises it by its start.
constexpr std::uint8_t kReportDescriptor[] = {
    0x05, 0x01, 0x09, 0x06, 0xa1, 0x01, 0x85, 0x01, 0x05, 0x07, 0x19, 0xe0, 0x29, 0xe7, 0x15, 0x00, 0x25, 0x01, 0x75,
    0x01, 0x95, 0x08, 0x81, 0x02, 0x95, 0x01, 0x75, 0x08, 0x81, 0x01, 0x95, 0x05, 0x75, 0x01, 0x05, 0x08, 0x19, 0x01,
    0x29, 0x05, 0x91, 0x02, 0x95, 0x01, 0x75, 0x03, 0x91, 0x01, 0x95, 0x06, 0x75, 0x08, 0x15, 0x00, 0x26, 0xff, 0x00,
    0x05, 0x07, 0x19, 0x00, 0x29, 0xff, 0x81, 0x00, 0x05, 0x0c, 0x75, 0x01, 0x95, 0x01, 0x09, 0xb8, 0x15, 0x00, 0x25,
    0x01, 0x81, 0x02, 0x05, 0xff, 0x09, 0x03, 0x75, 0x07, 0x95, 0x01, 0x81, 0x02, 0xc0,
};

// macOS virtual key code (HIToolbox Events.h kVK_*) -> HID keyboard page usage (HUTRR, page 0x07).
// Positions, not characters: the server's US layout key lands on the same key here.
constexpr std::uint8_t kMacToHid[128] = {
    /* 0x00 A S D F H G Z X */ 0x04, 0x16, 0x07, 0x09, 0x0b, 0x0a, 0x1d, 0x1b,
    /* 0x08 C V § B Q W E R */ 0x06, 0x19, 0x64, 0x05, 0x14, 0x1a, 0x08, 0x15,
    /* 0x10 Y T 1 2 3 4 6 5 */ 0x1c, 0x17, 0x1e, 0x1f, 0x20, 0x21, 0x23, 0x22,
    /* 0x18 = 9 7 - 8 0 ] O */ 0x2e, 0x26, 0x24, 0x2d, 0x25, 0x27, 0x30, 0x12,
    /* 0x20 U [ I P Ret L J ' */ 0x18, 0x2f, 0x0c, 0x13, 0x28, 0x0f, 0x0d, 0x34,
    /* 0x28 K ; \ , / N M . */ 0x0e, 0x33, 0x31, 0x36, 0x38, 0x11, 0x10, 0x37,
    /* 0x30 Tab Space ` Delete - Esc RCmd Cmd */ 0x2b, 0x2c, 0x35, 0x2a, 0x00, 0x29, 0xe7, 0xe3,
    /* 0x38 Shift Caps Opt Ctrl RShift ROpt RCtrl fn */ 0xe1, 0x39, 0xe2, 0xe0, 0xe5, 0xe6, 0xe4, 0x00,
    /* 0x40 F17 KP. - KP* - KP+ - Clear */ 0x6c, 0x63, 0x00, 0x55, 0x00, 0x57, 0x00, 0x53,
    /* 0x48 VolUp VolDown Mute KP/ KPEnter - KP- F18 */ 0x80, 0x81, 0x7f, 0x54, 0x58, 0x00, 0x56, 0x6d,
    /* 0x50 F19 KP= KP0 KP1 KP2 KP3 KP4 KP5 */ 0x6e, 0x67, 0x62, 0x59, 0x5a, 0x5b, 0x5c, 0x5d,
    /* 0x58 KP6 KP7 F20 KP8 KP9 Yen Underscore KP, */ 0x5e, 0x5f, 0x6f, 0x60, 0x61, 0x89, 0x87, 0x85,
    /* 0x60 F5 F6 F7 F3 F8 F9 Eisu F11 */ 0x3e, 0x3f, 0x40, 0x3c, 0x41, 0x42, 0x91, 0x44,
    /* 0x68 Kana F13 F16 F14 - F10 Menu F12 */ 0x90, 0x68, 0x6b, 0x69, 0x00, 0x43, 0x65, 0x45,
    /* 0x70 - F15 Help Home PgUp FwdDel F4 End */ 0x00, 0x6a, 0x49, 0x4a, 0x4b, 0x4c, 0x3d, 0x4d,
    /* 0x78 F2 PgDn F1 Left Right Down Up - */ 0x3b, 0x4e, 0x3a, 0x50, 0x4f, 0x51, 0x52, 0x00,
};

bool writeEvent(int fd, const uhid_event &ev)
{
  return write(fd, &ev, sizeof(ev)) == static_cast<ssize_t>(sizeof(ev));
}

} // namespace

void UhidKeyboard::preopen()
{
  // only while running setgid; otherwise the constructor opens it (works if the user may)
  if (getegid() == getgid())
    return;
  s_fd = open("/dev/uhid", O_RDWR | O_NONBLOCK | O_CLOEXEC);
  s_preopenErrno = s_fd < 0 ? errno : 0;
}

std::uint8_t UhidKeyboard::usageForMacKey(std::uint32_t macVirtualKey)
{
  return macVirtualKey < sizeof(kMacToHid) ? kMacToHid[macVirtualKey] : 0;
}

std::array<std::uint8_t, 10> UhidKeyboard::report(std::uint8_t modifiers, const std::array<std::uint8_t, 6> &keys)
{
  std::array<std::uint8_t, 10> r{};
  r[0] = 1;
  r[1] = modifiers;
  std::copy(keys.begin(), keys.end(), r.begin() + 3);
  return r;
}

UhidKeyboard::UhidKeyboard()
{
  if (s_fd < 0)
    s_fd = open("/dev/uhid", O_RDWR | O_NONBLOCK | O_CLOEXEC);
  m_fd = s_fd;
  if (m_fd < 0) {
    LOG_WARN("virtual keyboard: cannot open /dev/uhid: %s", strerror(s_preopenErrno ? s_preopenErrno : errno));
    return;
  }

  uhid_event ev{};
  ev.type = UHID_CREATE2;
  auto &c = ev.u.create2;
  std::strncpy(reinterpret_cast<char *>(c.name), virtualDeviceName("Deskflow Mac Keyboard").c_str(), sizeof(c.name) - 1);
  std::strncpy(reinterpret_cast<char *>(c.phys), "deskflow", sizeof(c.phys) - 1);
  c.rd_size = sizeof(kReportDescriptor);
  c.bus = BUS_VIRTUAL;
  c.vendor = 0x05ac;
  c.product = 0x027c;
  c.version = 1;
  std::memcpy(c.rd_data, kReportDescriptor, sizeof(kReportDescriptor));
  if (!writeEvent(m_fd, ev)) {
    LOG_WARN("virtual keyboard: uhid create failed: %s", strerror(errno));
    return;
  }
  m_created = true;
  LOG_INFO("virtual keyboard: created (uhid, Apple keyboard report format); keys go by physical position");
}

UhidKeyboard::~UhidKeyboard()
{
  if (!m_created)
    return;
  releaseAll();
  uhid_event ev{};
  ev.type = UHID_DESTROY;
  writeEvent(m_fd, ev);
}

bool UhidKeyboard::press(std::uint32_t macVirtualKey)
{
  const auto usage = usageForMacKey(macVirtualKey);
  if (!m_created || usage == 0)
    return false;
  if (usage >= 0xe0) {
    m_modifiers |= static_cast<std::uint8_t>(1u << (usage - 0xe0));
  } else if (std::find(m_keys.begin(), m_keys.end(), usage) == m_keys.end()) {
    auto slot = std::find(m_keys.begin(), m_keys.end(), 0);
    if (slot == m_keys.end()) {
      LOG_DEBUG("virtual keyboard: more than 6 keys down, ignoring usage 0x%02x", usage);
      return true;
    }
    *slot = usage;
  }
  return send();
}

bool UhidKeyboard::release(std::uint32_t macVirtualKey)
{
  const auto usage = usageForMacKey(macVirtualKey);
  if (!m_created || usage == 0)
    return false;
  if (usage >= 0xe0) {
    m_modifiers &= static_cast<std::uint8_t>(~(1u << (usage - 0xe0)));
  } else {
    // keep the order of the remaining keys, like a real keyboard's rollover
    auto end = std::remove(m_keys.begin(), m_keys.end(), usage);
    std::fill(end, m_keys.end(), 0);
  }
  return send();
}

bool UhidKeyboard::isDown(std::uint32_t macVirtualKey) const
{
  const auto usage = usageForMacKey(macVirtualKey);
  if (usage == 0)
    return false;
  if (usage >= 0xe0)
    return (m_modifiers >> (usage - 0xe0)) & 1;
  return std::find(m_keys.begin(), m_keys.end(), usage) != m_keys.end();
}

void UhidKeyboard::releaseAll()
{
  if (!m_created || (m_modifiers == 0 && std::all_of(m_keys.begin(), m_keys.end(), [](auto k) { return k == 0; })))
    return;
  // keys first, then modifiers, as fingers leave a real keyboard (one report would release the
  // modifiers first: the kernel reports the modifier bits before the key slots)
  m_keys.fill(0);
  send();
  m_modifiers = 0;
  send();
}

bool UhidKeyboard::send()
{
  drain();
  uhid_event ev{};
  ev.type = UHID_INPUT2;
  const auto r = report(m_modifiers, m_keys);
  ev.u.input2.size = r.size();
  std::memcpy(ev.u.input2.data, r.data(), r.size());
  if (!writeEvent(m_fd, ev)) {
    LOG_WARN("virtual keyboard: uhid input failed: %s", strerror(errno));
  }
  return true;
}

void UhidKeyboard::drain()
{
  // The kernel queues events for us (start/open/close, LED output reports). Nobody needs them, but
  // a report request has to be answered or the kernel waits for it; reply that there is none.
  uhid_event ev{};
  while (read(m_fd, &ev, sizeof(ev)) > 0) {
    uhid_event reply{};
    if (ev.type == UHID_GET_REPORT) {
      reply.type = UHID_GET_REPORT_REPLY;
      reply.u.get_report_reply.id = ev.u.get_report.id;
      reply.u.get_report_reply.err = EIO;
      writeEvent(m_fd, reply);
    } else if (ev.type == UHID_SET_REPORT) {
      reply.type = UHID_SET_REPORT_REPLY;
      reply.u.set_report_reply.id = ev.u.set_report.id;
      reply.u.set_report_reply.err = EIO;
      writeEvent(m_fd, reply);
    }
  }
}

} // namespace deskflow
