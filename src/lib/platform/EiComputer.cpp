/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025 - 2026 Deskflow Developers
 * SPDX-FileCopyrightText: (C) 2024, 2026 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2022, 2026 Red Hat, Inc.
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "platform/EiComputer.h"

#include "base/IEventQueue.h"
#include "base/Log.h"
#include "common/Constants.h"
#include "common/Settings.h"
#include "deskflow/App.h"
#include "deskflow/ClipboardSync.h"
#include "deskflow/IComputer.h"
#include "deskflow/OptionTypes.h"
#include "platform/EiClipboard.h"
#include "platform/EiEventQueueBuffer.h"
#include "platform/EiKeyState.h"
#ifdef HAVE_GNOME_DESKTOP
#include "platform/GnomeDesktop.h"
#endif
#include "platform/PortalInputCapture.h"
#include "platform/MutterRemoteDesktop.h"
#include "platform/PortalRemoteDesktop.h"
#include "platform/RtkitPriority.h"
#ifdef HAVE_LIBPORTAL_CLIPBOARD
#include "platform/PortalClipboard.h"
#endif

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <unistd.h>
#include <vector>

// Values are in fractional wheel-click units (1.0 == one full 120-unit click) for trackpad
// and pixels in scroll wheel events.
struct ScrollRemainder
{
  double x;
  double y;
};

namespace deskflow {

EiComputer::EiComputer(bool isPrimary, IEventQueue *events, bool usePortal)
    : PlatformComputer{events},
      m_isPrimary{isPrimary},
      m_events{events},
      m_w{1},
      m_h{1},
      m_isOnComputer{isPrimary}
{
  deskflow::installRtkitThreadPriority(); // fork: highest scheduling for the input threads
  if (!isPrimary) {
    // fork: no server yet, so a file left by a run that did not exit cleanly is wrong
    m_serverAppearanceFile.removeLeftover();
    // a signal sent to the process ends it without any cleanup (the Qt main thread does not block
    // them): the file goes then, too
    m_serverAppearanceFile.removeOnTerminatingSignal(true);
    m_activity = std::make_unique<deskflow::UinputActivity>();
    m_kernelPointer = std::make_unique<deskflow::UinputPointer>();
    m_preferKernelPointer = Settings::value(Settings::Client::KernelPointer).toBool();
    LOG_INFO(
        "relayed mouse: %s", !m_kernelPointer->isAvailable() ? "libei (no /dev/uinput)"
                             : m_preferKernelPointer        ? "kernel pointer (uinput)"
                                                            : "libei, kernel pointer while there is none"
    );
  }
  initEi();
  m_keyState = new EiKeyState(this, events);
  // install event handlers
  m_events->addHandler(EventTypes::System, m_events->getSystemTarget(), [this](const auto &e) {
    handleSystemEvent(e);
  });

  if (usePortal) {
    m_events->addHandler(EventTypes::EIConnected, getEventTarget(), [this](const auto &e) {
      handleConnectedToEisEvent(e);
    });
    if (isPrimary) {
      // Portal input capture manages its own clipboard
      m_portalInputCapture = new PortalInputCapture(this, m_events);
#ifdef HAVE_LIBPORTAL_SHORTCUTS
      m_portalGlobalShortcuts = new PortalGlobalShortcuts(this, m_events);
#endif
    } else {
      m_events->addHandler(EventTypes::EISessionClosed, getEventTarget(), [this](const auto &) {
        handlePortalSessionClosed();
      });
      // fork: on GNOME no session at all when Xwayland is there (the
      // keyboard, mouse and touchpad are kernel devices); else GNOME's own
      // remote desktop session, which needs no permission dialog and no
      // restore token; the portal stays for other desktops
      const auto mode = Settings::value(Settings::Client::RemoteDesktop).toString();
#ifdef HAVE_GNOME_DESKTOP
      // the keyboard must be the uhid one too: keys it cannot send go through libei
      // (brightness, volume and other keys it has no position for go through
      // the special keys device)
      if (mode == QStringLiteral("auto") && m_preferKernelPointer && kernelPointer(nullptr) &&
          Settings::value(Settings::Client::UhidKeyboard).toBool() && GnomeDesktop::isUsable() &&
          kernelKeysAvailable()) {
        LOG_INFO(
            "remote desktop: none (keyboard, mouse and touchpad are kernel devices, the clipboard goes through "
            "Xwayland)"
        );
        m_events->addHandler(EventTypes::DesktopShapeChanged, getEventTarget(), [this](const auto &e) {
          const auto *shape = static_cast<GnomeDesktop::Shape *>(e.getData());
          applyShape(shape->x, shape->y, shape->w, shape->h);
        });
        m_remoteDesktop = new GnomeDesktop(this, m_events);
      } else
#endif
          if (mode != QStringLiteral("portal") && MutterRemoteDesktop::isAvailable()) {
        LOG_INFO("remote desktop: using GNOME's own session (no portal, no permission dialog)");
        m_remoteDesktop = new MutterRemoteDesktop(this, m_events);
      } else {
        m_remoteDesktop = new PortalRemoteDesktop(this, m_events);
      }
      // Create clipboard for remote desktop (secondary computer)
      m_clipboard = new EiClipboard(kClipboardClipboard);
    }
  } else {
    // Note: socket backend does not support reconnections
    if (auto rc = ei_setup_backend_socket(m_ei, nullptr); rc != 0) {
      LOG_ERR("ei init error: %s", strerror(-rc));
      throw std::runtime_error("failed to init ei context");
    }
    // Create clipboard for socket backend
    m_clipboard = new EiClipboard(kClipboardClipboard);
  }

  // disable sleep if the flag is set
  if (Settings::value(Settings::Core::PreventSleep).toBool()) {
    m_powerManager.disableSleep();
  }
}

EiComputer::~EiComputer()
{
  m_events->adoptBuffer(nullptr);
  m_events->removeHandler(EventTypes::System, m_events->getSystemTarget());
  m_events->removeHandler(EventTypes::DesktopShapeChanged, getEventTarget());

  cancelIdleEmulationTimer();

  revokeServerAppearance(); // fork

  cleanupEi();

  delete m_keyState;
  delete m_clipboard;

#ifdef HAVE_LIBPORTAL_SHORTCUTS
  delete m_portalGlobalShortcuts;
#endif
  delete m_portalInputCapture;
  delete m_remoteDesktop;
}

void EiComputer::eiLogEvent(ei_log_priority priority, const char *message) const
{
  switch (priority) {
  case EI_LOG_PRIORITY_DEBUG:
    LOG_VERBOSE("ei: %s", message);
    break;
  case EI_LOG_PRIORITY_INFO:
    LOG_INFO("ei: %s", message);
    break;
  case EI_LOG_PRIORITY_WARNING:
    LOG_WARN("ei: %s", message);
    break;
  case EI_LOG_PRIORITY_ERROR:
    LOG_ERR("ei: %s", message);
    break;
  default:
    LOG_PRINT("ei: %s", message);
    break;
  }
}

void EiComputer::initEi()
{
  if (m_isPrimary) {
    m_ei = ei_new_receiver(nullptr); // we receive from the display server
  } else {
    m_ei = ei_new_sender(nullptr); // we send to the display server
  }
  ei_set_user_data(m_ei, this);
  ei_log_set_priority(m_ei, EI_LOG_PRIORITY_DEBUG);
  ei_log_set_handler(m_ei, handleEiLogEvent);
  std::string configName = kAppId;
  ei_configure_name(m_ei, configName.append(" client").c_str());

  // install the platform event queue
  m_events->adoptBuffer(nullptr);
  m_events->adoptBuffer(new EiEventQueueBuffer(m_ei, m_events));
}

void EiComputer::cleanupEi()
{
  // fork: the devices of the next session start out not emulating; without
  // this, after a session ended while emulating (screen locked with the cursor
  // here), ensureEmulating() skipped start_emulating on the new devices and
  // every motion failed ("device is not emulating") until the idle timer ran
  m_isEmulating = false;
  cancelIdleEmulationTimer();

  for (auto device : m_eiDevices) {
    delete static_cast<ScrollRemainder *>(ei_device_get_user_data(device));
    ei_device_set_user_data(device, nullptr);
  }

  if (m_eiPointer) {
    m_eiPointer = ei_device_unref(m_eiPointer);
  }
  if (m_eiKeyboard) {
    m_eiKeyboard = ei_device_unref(m_eiKeyboard);
  }
  if (m_eiAbs) {
    m_eiAbs = ei_device_unref(m_eiAbs);
  }
  m_eiSeat = ei_seat_unref(m_eiSeat);
  for (auto device : m_eiDevices) {
    ei_device_unref(device);
  }
  m_eiDevices.clear();
  m_ei = ei_unref(m_ei);
}

void *EiComputer::getEventTarget() const
{
  return const_cast<void *>(static_cast<const void *>(this));
}

bool EiComputer::getClipboard(ClipboardID id, IClipboard *clipboard) const
{
  // If using portal input capture, get clipboard from there
  if (m_portalInputCapture) {
    const auto sourceClipboard = m_portalInputCapture->getClipboard(id);
    if (!sourceClipboard) {
      return false;
    }
    return IClipboard::copy(clipboard, sourceClipboard);
  }

#ifdef HAVE_LIBPORTAL_CLIPBOARD
  // fork (clipboard v2): the portal clipboard is kept as an item; old-protocol
  // servers get it converted
  if (m_remoteDesktop) {
    if (auto item = clipboardItem(); item && id == kClipboardClipboard) {
      PortalClipboard::itemToLegacy(*item, *clipboard);
    } else {
      clipboard->open(0);
      clipboard->empty();
      clipboard->close();
    }
    return true;
  }
#endif

  // Otherwise use our own clipboard
  if (!m_clipboard) {
    return false;
  }

  return IClipboard::copy(clipboard, m_clipboard);
}

void EiComputer::getShape(int32_t &x, int32_t &y, int32_t &w, int32_t &h) const
{
  x = m_x;
  y = m_y;
  w = m_w;
  h = m_h;
}

void EiComputer::getCursorPos(int32_t &x, int32_t &y) const
{
  x = m_cursorX;
  y = m_cursorY;
}

void EiComputer::reconfigure(uint32_t activeSides)
{
  const static auto sidesText = sidesMaskToString(activeSides);
  LOG_DEBUG("active sides: %s (0x%02x)", sidesText.c_str(), activeSides);
  m_activeSides = activeSides;
}

std::uint32_t EiComputer::activeSides()
{
  return m_activeSides;
}

void EiComputer::warpCursor(int32_t x, int32_t y)
{
  m_cursorX = x;
  m_cursorY = y;
}

std::uint32_t EiComputer::registerHotKey(KeyID key, KeyModifierMask mask)
{
  static std::uint32_t next_id;
  std::uint32_t id = std::max(++next_id, 1u);

  // Bug: id rollover means duplicate hotkey ids. Oh well.

  auto set = m_hotkeys.find(key);
  if (set == m_hotkeys.end()) {
    m_hotkeys.try_emplace(key, HotKeySet{key});
    set = m_hotkeys.find(key);
  }
  set->second.addItem(HotKeyItem(mask, id));

  updatePortalGlobalShortcuts();

  return id;
}

void EiComputer::unregisterHotKey(uint32_t id)
{
  for (auto it = m_hotkeys.begin(); it != m_hotkeys.end(); ++it) {
    if (it->second.removeById(id)) {
      if (it->second.empty())
        m_hotkeys.erase(it);
      updatePortalGlobalShortcuts();
      break;
    }
  }
}

void EiComputer::updatePortalGlobalShortcuts()
{
#ifdef HAVE_LIBPORTAL_SHORTCUTS
  if (!m_portalGlobalShortcuts) {
    return;
  }

  if (!m_activated) {
    return;
  }

  std::vector<PortalGlobalShortcuts::HotKey> hotkeys;

  for (const auto &[key, set] : m_hotkeys) {
    (void)key;

    const auto setHotKeys = set.getPortalHotKeys();
    hotkeys.insert(hotkeys.end(), setHotKeys.begin(), setHotKeys.end());
  }

  m_portalGlobalShortcuts->setHotKeys(std::move(hotkeys));
#endif
}

void EiComputer::fakeInputBegin()
{
  // FIXME -- not implemented
}

void EiComputer::fakeInputEnd()
{
  // FIXME -- not implemented
}

std::int32_t EiComputer::getJumpZoneSize() const
{
  return 1;
}

bool EiComputer::isAnyMouseButtonDown(uint32_t &buttonID) const
{
  if (m_buttons.none())
    return false;

  buttonID = std::countr_zero(m_buttons.to_ulong());
  return true;
}

void EiComputer::getCursorCenter(int32_t &x, int32_t &y) const
{
  x = m_x + m_w / 2;
  y = m_y + m_h / 2;
}

void EiComputer::fakeMouseButton(ButtonID button, bool press)
{
  uint32_t code;

  if (!m_eiPointer && !kernelPointer(nullptr))
    return;

  switch (button) {
  case kButtonLeft:
    code = 0x110; // BTN_LEFT
    break;
  case kButtonMiddle:
    code = 0x112; // BTN_MIDDLE
    break;
  case kButtonRight:
    code = 0x111; // BTN_RIGHT
    break;
  default:
    code = 0x110 + (button - 1);
    break;
  }

  if (kernelPointer(m_eiPointer)) {
    m_kernelPointer->button(static_cast<uint16_t>(code), press);
    return;
  }
  ensureEmulating();
  ei_device_button_button(m_eiPointer, code, press);
  ei_device_frame(m_eiPointer, ei_now(m_ei));
}

void EiComputer::fakeMouseMove(int32_t x, int32_t y)
{
  // We get one motion event before enter() with the target position
  if (!m_isOnComputer) {
    m_cursorX = x;
    m_cursorY = y;
    return;
  }

  if (!m_eiAbs || kernelPointer(m_eiAbs)) {
    m_cursorX = x;
    m_cursorY = y;
    if (kernelPointer(m_eiAbs) && m_isShapeInitialized)
      m_kernelPointer->moveTo(x, y, m_x, m_y, m_w - m_x, m_h - m_y);
    return;
  }

  ensureEmulating();
  ei_device_pointer_motion_absolute(m_eiAbs, x, y);
  ei_device_frame(m_eiAbs, ei_now(m_ei));
}

void EiComputer::fakeMouseRelativeMove(int32_t dx, int32_t dy) const
{
  if (!m_eiPointer || kernelPointer(m_eiPointer)) {
    // fork: the kernel pointer is absolute: move it by as much
    if (kernelPointer(m_eiPointer) && m_isShapeInitialized) {
      auto *self = const_cast<EiComputer *>(this);
      self->m_cursorX = std::clamp(m_cursorX + dx, static_cast<int32_t>(m_x), static_cast<int32_t>(m_w) - 1);
      self->m_cursorY = std::clamp(m_cursorY + dy, static_cast<int32_t>(m_y), static_cast<int32_t>(m_h) - 1);
      m_kernelPointer->moveTo(m_cursorX, m_cursorY, m_x, m_y, m_w - m_x, m_h - m_y);
    }
    return;
  }

  ensureEmulating();
  ei_device_pointer_motion(m_eiPointer, dx, dy);
  ei_device_frame(m_eiPointer, ei_now(m_ei));
}

void EiComputer::fakeMouseWheel(ScrollDelta delta) const
{
  if (!m_eiPointer || kernelPointer(m_eiPointer)) {
    if (kernelPointer(m_eiPointer)) {
      double x = delta.x;
      double y = delta.y;
      applyScrollModifier(x, y);
      m_kernelPointer->wheel(x * 120.0 / s_scrollDelta, y * 120.0 / s_scrollDelta);
    }
    return;
  }

  // fork: send a smooth scroll delta instead of ei_device_scroll_discrete.
  // mutter divides discrete values by 120 and drops the remainder, so any
  // delta below one notch (trackpad and smooth-scrolling mice forwarded from a
  // macOS server, or a notch times a scale below 1) did not scroll at all.
  // mutter treats a smooth delta of 10 as one notch (value120 = delta * 12) and
  // accumulates the rest, so whole notches still produce wheel clicks.
  double x = delta.x;
  double y = delta.y;
  applyScrollModifier(x, y);
  if (x == 0.0 && y == 0.0)
    return;
  // libei and deskflow seem to use opposite directions, so we have
  // to send EI the opposite of the value received if we want to remain
  // compatible with other platforms (including X11).
  ensureEmulating();
  ei_device_scroll_delta(m_eiPointer, -x * 10.0 / s_scrollDelta, -y * 10.0 / s_scrollDelta);
  ei_device_frame(m_eiPointer, ei_now(m_ei));
}

bool EiComputer::canFakeTouch() const
{
  // fork
  if (m_isPrimary) {
    return false;
  }
  if (!m_touchpad) {
    m_touchpad = std::make_unique<deskflow::UinputTouchpad>();
  }
  return m_touchpad->isAvailable();
}

void EiComputer::fakeTouchFrame(uint16_t widthMm100, uint16_t heightMm100, const std::vector<uint32_t> &fingers) const
{
  // fork
  if (canFakeTouch()) {
    m_touchpad->frame(widthMm100, heightMm100, fingers);
  }
}

void EiComputer::fakeScreenZoom(uint8_t action, int32_t ratioMilli) const
{
  // fork: GNOME's magnifier (the system-wide zoom), like macOS accessibility zoom
  if (m_isPrimary) {
    return;
  }
  if (action == 0) {
    GnomeMagnifier::toggle();
  } else {
    GnomeMagnifier::drag(ratioMilli / 1000.0, action == 2);
  }
}

bool EiComputer::kernelKeysAvailable()
{
  if (!m_kernelKeys)
    m_kernelKeys = std::make_unique<deskflow::UinputKeys>();
  return m_kernelKeys->isAvailable();
}

void EiComputer::fakeKey(uint32_t keycode, bool isDown) const
{
  if (!m_eiKeyboard) {
    // fork: no session (GnomeDesktop): the special keys device
    if (m_kernelKeys && m_kernelKeys->isAvailable()) {
      m_keyState->updateXkbState(keycode + 8, isDown);
      m_kernelKeys->key(keycode, isDown);
      if (m_activity)
        m_activity->pulseThrottled();
    } else {
      LOG_DEBUG("key %u dropped: no keyboard to send it through", keycode);
    }
    return;
  }

  auto xkbKeycode = keycode + 8;
  m_keyState->updateXkbState(xkbKeycode, isDown);
  ensureEmulating();
  ei_device_keyboard_key(m_eiKeyboard, keycode, isDown);
  ei_device_frame(m_eiKeyboard, ei_now(m_ei));
}

void EiComputer::enable()
{
  m_activated = true;
  updatePortalGlobalShortcuts();
}

void EiComputer::disable()
{
  m_activated = false;
  // fork: disconnected from the server (Client::cleanupComputer)
  revokeServerAppearance();
}

void EiComputer::revokeServerAppearance()
{
  if (m_serverAppearanceFile.revoke()) {
    LOG_INFO("server appearance: no server any more, removed %s", m_serverAppearanceFile.path().c_str());
  }
}

void EiComputer::cancelIdleEmulationTimer() const
{
  if (m_idleEmulationTimer) {
    m_events->removeHandler(EventTypes::Timer, m_idleEmulationTimer);
    m_events->deleteTimer(m_idleEmulationTimer);
    m_idleEmulationTimer = nullptr;
  }
}

void EiComputer::ensureEmulating() const
{
  if (m_isPrimary || !m_isOnComputer)
    return;

  if (m_activity)
    m_activity->pulseThrottled();

  if (!m_isEmulating) {
    ++m_sequenceNumber;
    if (m_eiPointer)
      ei_device_start_emulating(m_eiPointer, m_sequenceNumber);
    if (m_eiKeyboard)
      ei_device_start_emulating(m_eiKeyboard, m_sequenceNumber);
    if (m_eiAbs)
      ei_device_start_emulating(m_eiAbs, m_sequenceNumber);
    m_isEmulating = true;
  }

  cancelIdleEmulationTimer();
  if (Settings::value(Settings::Core::PreventSleep).toBool())
    return;

  m_idleEmulationTimer = m_events->newOneShotTimer(s_idleEmulationTimeout, nullptr);
  m_events->addHandler(EventTypes::Timer, m_idleEmulationTimer, [this](const auto &) { stopEmulating(); });
}

void EiComputer::stopEmulating() const
{
  cancelIdleEmulationTimer();
  if (!m_isEmulating)
    return;
  if (m_eiPointer)
    ei_device_stop_emulating(m_eiPointer);
  if (m_eiKeyboard)
    ei_device_stop_emulating(m_eiKeyboard);
  if (m_eiAbs)
    ei_device_stop_emulating(m_eiAbs);
  m_isEmulating = false;
}

void EiComputer::enter()
{
  m_isOnComputer = true;
  if (!m_isPrimary && m_activity) {
    m_activity->pulse(); // wake a blanked screen, as a local mouse would
  }
  if (!m_isPrimary && (m_eiAbs || kernelPointer(nullptr))) {
    // Emulation is started lazily by ensureEmulating() on the first injected
    // input and released again after a short idle, so this computer can DPMS-sleep
    // while the cursor sits here with no relayed activity.
    fakeMouseMove(m_cursorX, m_cursorY);
  } else if (m_isPrimary) {
    LOG_DEBUG("releasing input capture at x=%i y=%i", m_cursorX, m_cursorY);
    m_portalInputCapture->release(m_cursorX, m_cursorY);
    // no more button events once capture is released, so drop any held state
    updateButtons();
  }
}

bool EiComputer::canLeave()
{
  return true;
}

void EiComputer::leave()
{
  if (!m_isPrimary) {
    stopEmulating();
  }

  m_isOnComputer = false;
}

bool EiComputer::setClipboard(ClipboardID id, const IClipboard *clipboard)
{
  if (!clipboard) {
    return false;
  }

  // If using portal input capture, set clipboard there
  if (m_portalInputCapture) {
    IClipboard *targetClipboard = m_portalInputCapture->getClipboard(id);
    if (!targetClipboard) {
      return false;
    }
    return IClipboard::copy(targetClipboard, clipboard);
  }

#ifdef HAVE_LIBPORTAL_CLIPBOARD
  if (m_remoteDesktop) {
    if (id == kClipboardClipboard)
      setClipboardItem(ClipboardItem::fromLegacy(*clipboard));
    return true;
  }
#endif

  // Otherwise use our own clipboard
  if (!m_clipboard) {
    return false;
  }

  bool ok = IClipboard::copy(m_clipboard, clipboard);

  if (ok && m_remoteDesktop && id == kClipboardClipboard) {
    m_remoteDesktop->claimClipboard();
  }

  return ok;
}

bool EiComputer::supportsClipboardItems() const
{
#ifdef HAVE_LIBPORTAL_CLIPBOARD
  return m_remoteDesktop != nullptr;
#else
  return false;
#endif
}

void EiComputer::setClipboardItem(ClipboardItemPtr item)
{
  if (!item)
    return;
  {
    std::scoped_lock lock(m_clipboardItemMutex);
    m_clipboardItem = std::move(item);
  }
  if (m_remoteDesktop)
    m_remoteDesktop->claimClipboard();
}

ClipboardItemPtr EiComputer::clipboardItem() const
{
  std::scoped_lock lock(m_clipboardItemMutex);
  return m_clipboardItem;
}

void EiComputer::onLocalClipboardItem(ClipboardItemPtr item) const
{
  {
    std::scoped_lock lock(m_clipboardItemMutex);
    m_clipboardItem = item;
  }
  // v2 peers take the item; old-protocol servers are told the clipboard changed
  m_events->addEvent(
      Event(EventTypes::ClipboardItemReady, getEventTarget(), new ClipboardItemEventData(std::move(item)))
  );
  sendClipboardEvent(EventTypes::ClipboardGrabbed, kClipboardClipboard);
}

void EiComputer::checkClipboards()
{
  // For portal-based input capture, clipboard changes come via portal events
  // For socket-based, clipboard is passive and changes are sent explicitly
  // Nothing to do here
}

void EiComputer::openScreensaver(bool notify)
{
  // FIXME
}

void EiComputer::closeScreensaver()
{
  // FIXME
}

void EiComputer::screensaver(bool activate)
{
  // FIXME
}

void EiComputer::resetOptions()
{
  // Should reset options to neutral, see setOptions().
  // We don't have ei-specific options, nothing to do here
}

void EiComputer::setOptions(const OptionsList &options)
{
  for (auto it = options.begin(); it != options.end(); ++it) {
    if (*it == kOptionClipboardSharingSize) {
      ++it;
      if (it == options.end())
        break;
      m_maximumClipboardSize = *it;
      LOG_DEBUG("computer received clipboard size limit: %zu KB", m_maximumClipboardSize);
    } else if (*it == kOptionServerAppearance) {
      // fork: the server's light/dark appearance -> state file (ServerAppearanceFile.h)
      ++it;
      if (it == options.end())
        break;
      const uint32_t appearance = *it;
      const char *name = deskflow::ServerAppearanceFile::text(appearance);
      if (m_isPrimary) {
        continue;
      }
      if (!Settings::value(Settings::Client::FollowServerAppearance).toBool()) {
        LOG_INFO(
            "server appearance: %s (value %u), not followed (client/followServerAppearance is off)",
            name ? name : "unknown", appearance
        );
      } else if (!m_serverAppearanceFile.isUsable()) {
        LOG_INFO(
            "server appearance: %s (value %u), not written: XDG_RUNTIME_DIR is not set", name ? name : "unknown",
            appearance
        );
      } else if (name == nullptr) {
        LOG_INFO("server appearance: value %u is neither light nor dark, treated as none", appearance);
        revokeServerAppearance();
      } else if (m_serverAppearanceFile.write(appearance)) {
        LOG_INFO("server appearance: %s, wrote %s", name, m_serverAppearanceFile.path().c_str());
      } else {
        LOG_WARN("server appearance: %s, but failed to write %s", name, m_serverAppearanceFile.path().c_str());
      }
    }
  }
}

bool EiComputer::isPrimary() const
{
  return m_isPrimary;
}

void EiComputer::updateShape()
{
  std::uint32_t newW = 1;
  std::uint32_t newH = 1;
  std::uint32_t newX = std::numeric_limits<uint32_t>::max();
  std::uint32_t newY = std::numeric_limits<uint32_t>::max();
  bool foundRegion = false;
  for (auto it = m_eiDevices.begin(); it != m_eiDevices.end(); it++) {
    auto idx = 0;
    struct ei_region *r;
    while ((r = ei_device_get_region(*it, idx++)) != nullptr) {
      foundRegion = true;
      newX = std::min(ei_region_get_x(r), newX);
      newY = std::min(ei_region_get_y(r), newY);
      newW = std::max(ei_region_get_x(r) + ei_region_get_width(r), newW);
      newH = std::max(ei_region_get_y(r) + ei_region_get_height(r), newH);
    }
  }

  if (!foundRegion) {
    LOG_DEBUG("logical output size: unchanged (no region-reporting device present)");
    return;
  }
  applyShape(newX, newY, newW, newH);
}

void EiComputer::applyShape(std::uint32_t newX, std::uint32_t newY, std::uint32_t newW, std::uint32_t newH)
{
  LOG_DEBUG("logical output size: %dx%d@%d.%d", newW, newH, newX, newY);

  const bool changed = newX != m_x || newY != m_y || newW != m_w || newH != m_h;

  if (!m_isShapeInitialized) {
    m_cursorX = newX + newW / 2;
    m_cursorY = newY + newH / 2;
    m_isShapeInitialized = true;
  } else if (changed) {
    m_cursorX = std::clamp(m_cursorX, static_cast<int32_t>(newX), static_cast<int32_t>(newX + newW - 1));
    m_cursorY = std::clamp(m_cursorY, static_cast<int32_t>(newY), static_cast<int32_t>(newY + newH - 1));
  }

  m_x = newX;
  m_y = newY;
  m_w = newW;
  m_h = newH;

  if (changed) {
    sendEvent(EventTypes::ComputerShapeChanged, nullptr);
  }
}

void EiComputer::addDevice(struct ei_device *device)
{
  LOG_DEBUG("adding device %s", ei_device_get_name(device));

  // Noteworthy: EI in principle supports multiple devices with multiple
  // capabilities, so there may be more than one logical pointer (or even
  // multiple seats). Supporting this is ... tricky so for now we go the easy
  // route: one device for each capability. Note this may be the same device
  // if the first device comes with multiple capabilities.

  if (!m_eiPointer && ei_device_has_capability(device, EI_DEVICE_CAP_POINTER) &&
      ei_device_has_capability(device, EI_DEVICE_CAP_BUTTON) &&
      ei_device_has_capability(device, EI_DEVICE_CAP_SCROLL)) {
    m_eiPointer = ei_device_ref(device);
  }

  if (!m_eiKeyboard && ei_device_has_capability(device, EI_DEVICE_CAP_KEYBOARD)) {
    m_eiKeyboard = ei_device_ref(device);

    if (auto keymap = ei_device_keyboard_get_keymap(device);
        keymap && ei_keymap_get_type(keymap) == EI_KEYMAP_TYPE_XKB) {
      int fd = ei_keymap_get_fd(keymap);
      size_t len = ei_keymap_get_size(keymap);
      m_keyState->init(fd, len);
    } else {
      // We rely on the EIS implementation to give us a keymap, otherwise we
      // really have no idea what a keycode means (other than it's linux/input.h
      // code) Where the EIS implementation does not tell us, we just default to
      // whatever libxkbcommon thinks is default. At least this way we can
      // influence with env vars what we get
      LOG_WARN("keyboard device %s does not have a keymap, we are guessing", ei_device_get_name(device));
      m_keyState->initDefaultKeymap();
    }
    m_keyState->updateKeyMap();
  }

  if (!m_eiAbs && ei_device_has_capability(device, EI_DEVICE_CAP_POINTER_ABSOLUTE) &&
      ei_device_has_capability(device, EI_DEVICE_CAP_BUTTON) &&
      ei_device_has_capability(device, EI_DEVICE_CAP_SCROLL)) {
    m_eiAbs = ei_device_ref(device);
  }

  m_eiDevices.emplace_back(ei_device_ref(device));

  updateShape();
}

void EiComputer::removeDevice(struct ei_device *device)
{
  LOG_DEBUG("removing device %s", ei_device_get_name(device));

  bool wasTracked = false;
  if (device == m_eiPointer) {
    m_eiPointer = ei_device_unref(m_eiPointer);
    wasTracked = true;
  }
  if (device == m_eiKeyboard) {
    m_eiKeyboard = ei_device_unref(m_eiKeyboard);
    wasTracked = true;
  }
  if (device == m_eiAbs) {
    m_eiAbs = ei_device_unref(m_eiAbs);
    wasTracked = true;
  }

  if (wasTracked) {
    m_isEmulating = false;
    cancelIdleEmulationTimer();
    // same as for a paused device: no release events follow a removal
    updateButtons();
  }

  delete static_cast<ScrollRemainder *>(ei_device_get_user_data(device));
  ei_device_set_user_data(device, nullptr);

  for (auto it = m_eiDevices.begin(); it != m_eiDevices.end();) {
    if (*it == device) {
      it = m_eiDevices.erase(it);
      ei_device_unref(device);
    } else {
      ++it;
    }
  }

  updateShape();
}

void EiComputer::sendEvent(EventTypes type, void *data)
{
  m_events->addEvent(Event(type, getEventTarget(), data));
}

void EiComputer::sendClipboardEvent(EventTypes type, ClipboardID id) const
{
  auto *info = static_cast<ClipboardInfo *>(malloc(sizeof(ClipboardInfo)));
  if (info == nullptr) {
    LOG_ERR("malloc failed for ClipboardInfo");
    return;
  }
  info->m_id = id;
  info->m_sequenceNumber = m_sequenceNumber;

  // Use const_cast to call non-const sendEvent from const method
  const_cast<EiComputer *>(this)->sendEvent(type, info);
}

void EiComputer::setSequenceNumber(uint32_t seqNum)
{
  m_sequenceNumber = seqNum;
}

ButtonID EiComputer::mapButtonFromEvdev(ei_event *event) const
{
  switch (ei_event_button_get_button(event)) {
  case 0x110:
    return kButtonLeft;
  case 0x111:
    return kButtonRight;
  case 0x112:
    return kButtonMiddle;
  case 0x113:
    return kButtonExtra0;
  case 0x114:
    return kButtonExtra1;
  default:
    return kButtonNone;
  }

  return kButtonNone;
}

bool EiComputer::onHotkey(KeyID keyid, bool isPressed, KeyModifierMask mask)
{
  // Check if the keyid is registered as a hotkey
  // This is the implementation if InputCapture is active. If InputCapture is not active,
  // the hotkey is handled by the portal and we don't get here.

  auto it = m_hotkeys.find(keyid);

  if (it == m_hotkeys.end()) {
    return false;
  }

  // Note: our mask (see on_key_event) only contains some modifiers
  // but we don't put a limitation on modifiers in the hotkeys. So some
  // key combinations may not work correctly, more effort is needed here.
  if (auto id = it->second.findByMask(mask); id != 0) {
    EventTypes type = isPressed ? EventTypes::PrimaryComputerHotkeyDown : EventTypes::PrimaryComputerHotkeyUp;
    sendEvent(type, HotKeyInfo::alloc(id));
    return true;
  }
  return false;
}

void EiComputer::onKeyEvent(ei_event *event)
{
  auto keycode = ei_event_keyboard_get_key(event);
  uint32_t keyval = keycode + 8;
  bool pressed = ei_event_keyboard_get_key_is_press(event);
  KeyID keyid = m_keyState->mapKeyFromKeyval(keyval);
  auto keybutton = static_cast<KeyButton>(keyval);
  bool repeat;

  m_keyState->updateXkbState(keyval, pressed);
  KeyModifierMask mask = m_keyState->pollActiveModifiers();

  repeat = pressed && m_lastPressed == keyid && keyid != kKeyNone;

  m_lastPressed = pressed ? keyid : kKeyNone;

  LOG_VERBOSE(
      "event: key %s%s keycode=%d keyid=%d mask=0x%x", pressed ? "press" : "release", repeat ? " (repeat)" : "",
      keycode, keyid, mask
  );

  if (m_isPrimary && onHotkey(keyid, pressed, mask)) {
    return;
  }

  if (keyid != kKeyNone) {
    m_keyState->sendKeyEvent(getEventTarget(), pressed, repeat, keyid, mask, 1, keybutton);
  }
}

void EiComputer::onButtonEvent(ei_event *event)
{
  assert(m_isPrimary);

  auto buttonID = mapButtonFromEvdev(event);
  bool pressed = ei_event_button_get_is_press(event);
  KeyModifierMask mask = m_keyState->pollActiveModifiers();

  LOG_VERBOSE("event: button %s button=%d mask=0x%x", pressed ? "press" : "release", buttonID, mask);

  if (buttonID == kButtonNone) {
    LOG_DEBUG("event: button not recognized");
    return;
  }

  m_buttons.set(buttonID, pressed);

  auto eventType = pressed ? EventTypes::PrimaryComputerButtonDown : EventTypes::PrimaryComputerButtonUp;

  sendEvent(eventType, ButtonInfo::alloc(buttonID, mask));
}

void EiComputer::onPointerScrollEvent(ei_event *event)
{
  // Smooth scroll deltas are in pixels. We accumulate them as fractional
  // wheel-click units and only send full wheel clicks (120 units each)
  // to the client. Sub-120 fractional clicks are silently ignored by
  // compositors on the receiving end, so accumulating full clicks avoids
  // flooding the network with events that the client drops anyway.
  static const double s_wheelClicksPerPixel = 0.1; // 10 pixels == 1 full wheel click

  assert(m_isPrimary);

  auto dx = ei_event_scroll_get_dx(event);
  auto dy = ei_event_scroll_get_dy(event);
  struct ei_device *device = ei_event_get_device(event);

  LOG_VERBOSE("event: scroll (%.2f, %.2f)", dx, dy);

  auto *remainder = static_cast<struct ScrollRemainder *>(ei_device_get_user_data(device));
  if (!remainder) {
    remainder = new ScrollRemainder();
    ei_device_set_user_data(device, remainder);
  }

  // Accumulate smooth scroll as fractional wheel clicks (1.0 == 120 units)
  double accX = remainder->x + dx * s_wheelClicksPerPixel;
  double accY = remainder->y + dy * s_wheelClicksPerPixel;

  // Only dispatch full wheel clicks. Use trunc (toward zero) not floor,
  // because floor(-0.3) == -1 which would fire a spurious click.
  double fullClicksX = std::trunc(accX);
  double fullClicksY = std::trunc(accY);

  // libei and deskflow seem to use opposite directions, so we have
  // to send the opposite of the value reported by EI if we want to
  // remain compatible with other platforms (including X11).
  if (fullClicksX != 0 || fullClicksY != 0) {
    sendEvent(
        EventTypes::PrimaryComputerWheel,
        WheelInfo::alloc(
            static_cast<int32_t>(-fullClicksX) * s_scrollDelta, static_cast<int32_t>(-fullClicksY) * s_scrollDelta
        )
    );
    accX -= fullClicksX;
    accY -= fullClicksY;
  }

  remainder->x = accX;
  remainder->y = accY;
}

void EiComputer::onPointerScrollDiscreteEvent(ei_event *event)
{
  // both libei and deskflow use multiples of 120 to represent
  // one scroll wheel click event

  assert(m_isPrimary);

  auto dx = ei_event_scroll_get_discrete_dx(event);
  auto dy = ei_event_scroll_get_discrete_dy(event);

  LOG_VERBOSE("event: scroll discrete (%d, %d)", dx, dy);

  // accumulate fractional ticks, then emit 120 units at a time
  struct ei_device *device = ei_event_get_device(event);
  auto *remainder = static_cast<struct ScrollRemainder *>(ei_device_get_user_data(device));
  if (!remainder) {
    remainder = new ScrollRemainder();
    ei_device_set_user_data(device, remainder);
  }

  double ax = remainder->x + dx;
  double ay = remainder->y + dy;
  auto cx = static_cast<int32_t>(ax / s_scrollDelta) * s_scrollDelta;
  auto cy = static_cast<int32_t>(ay / s_scrollDelta) * s_scrollDelta;
  remainder->x = ax - cx;
  remainder->y = ay - cy;

  // libei and deskflow seem to use opposite directions, so we have
  // to send the opposite of the value reported by EI if we want to
  // remain compatible with other platforms (including X11).
  if (cx != 0 || cy != 0)
    sendEvent(EventTypes::PrimaryComputerWheel, WheelInfo::alloc(-cx, -cy));
}

void EiComputer::onMotionEvent(ei_event *event)
{
  assert(m_isPrimary);

  auto dx = ei_event_pointer_get_dx(event);
  auto dy = ei_event_pointer_get_dy(event);
  if (!std::isfinite(dx) || !std::isfinite(dy)) {
    LOG_WARN("dropping pointer motion with non-finite delta: %g,%g", dx, dy);
    return;
  }

  if (m_isOnComputer) {
    LOG_DEBUG("event: motion on primary x=%i y=%i", m_cursorX, m_cursorY);
    sendEvent(EventTypes::PrimaryComputerMotionOnPrimary, MotionInfo::alloc(m_cursorX, m_cursorY));
    if (m_portalInputCapture->isActive()) {
      m_portalInputCapture->release();
    }
  } else {
    m_bufferDX += dx;
    m_bufferDY += dy;
    auto pixelDx = static_cast<std::int32_t>(m_bufferDX);
    auto pixelDy = static_cast<std::int32_t>(m_bufferDY);
    if (pixelDx || pixelDy) {
      LOG_VERBOSE("event: motion on secondary x=%d y=%d", pixelDx, pixelDy);
      sendEvent(EventTypes::PrimaryComputerMotionOnSecondary, MotionInfo::alloc(pixelDx, pixelDy));
      m_bufferDX -= pixelDx;
      m_bufferDY -= pixelDy;
    }
  }
}

void EiComputer::onAbsMotionEvent(const ei_event *) const
{
  assert(m_isPrimary);
}

void EiComputer::handleConnectedToEisEvent(const Event &event)
{
  int fd = static_cast<EiConnectInfo *>(event.getData())->m_fd;
  LOG_DEBUG("eis connection established, fd=%d", fd);

  auto rc = ei_setup_backend_fd(m_ei, fd);
  if (rc != 0) {
    LOG_WARN("failed to set up ei: %s", strerror(-rc));
  }
}

void EiComputer::handlePortalSessionClosed()
{
  // Portal may or may not EI_EVENT_DISCONNECT us before sending the DBus Closed
  // signal. Let's clean up either way.
  LOG_DEBUG("eis handling portal session closed");
  cleanupEi();
  initEi();
}

void EiComputer::handleSystemEvent(const Event &)
{
  std::scoped_lock lock{m_mutex};

  // Only one ei_dispatch per system event, see the comment in
  // EiEventQueueBuffer::addEvent
  ei_dispatch(m_ei);
  struct ei_event *event;

  while ((event = ei_get_event(m_ei)) != nullptr) {
    auto type = ei_event_get_type(event);
    auto seat = ei_event_get_seat(event);
    auto device = ei_event_get_device(event);

    switch (type) {
    case EI_EVENT_CONNECT:
      LOG_DEBUG("connected to eis");
      break;
    case EI_EVENT_SEAT_ADDED:
      if (!m_eiSeat) {
        m_eiSeat = ei_seat_ref(seat);
        ei_seat_bind_capabilities(
            m_eiSeat, EI_DEVICE_CAP_POINTER, EI_DEVICE_CAP_POINTER_ABSOLUTE, EI_DEVICE_CAP_KEYBOARD,
            EI_DEVICE_CAP_BUTTON, EI_DEVICE_CAP_SCROLL, nullptr
        );
        LOG_DEBUG("ei: using seat %s", ei_seat_get_name(m_eiSeat));
        // we don't care about touch
      }
      break;
    case EI_EVENT_DEVICE_ADDED:
      if (seat == m_eiSeat) {
        addDevice(device);
      } else {
        LOG_INFO("seat %s is ignored", ei_seat_get_name(m_eiSeat));
      }
      break;
    case EI_EVENT_DEVICE_REMOVED:
      removeDevice(device);
      break;
    case EI_EVENT_SEAT_REMOVED:
      if (seat == m_eiSeat) {
        m_eiSeat = ei_seat_unref(m_eiSeat);
      }
      break;
    case EI_EVENT_DISCONNECT:
      // We're using libei which emulates the various seat/device remove events
      // so by the time we get here our EiComputer should be in a neutral state.
      //
      // We must release the xdg-portal InputCapture in case it is still active
      // so that the cursor is usable and not stuck on the deskflow server.
      LOG_WARN("disconnected from eis, will afterwards commence attempt to reconnect");
      if (m_isPrimary) {
        LOG_DEBUG("re-allocating portal input capture connection and releasing active captures");
        if (m_portalInputCapture) {
          if (m_portalInputCapture->isActive()) {
            m_portalInputCapture->release();
          }
          delete m_portalInputCapture;
          m_portalInputCapture = new PortalInputCapture(this, this->m_events);
        }
      }
      this->handlePortalSessionClosed();
      break;
    case EI_EVENT_DEVICE_PAUSED:
      LOG_DEBUG("device %s is paused", ei_device_get_name(device));
      m_isEmulating = false;
      // a paused device is reset to neutral by the EIS side and sends no
      // further events, so the releases for held buttons never arrive
      updateButtons();
      cancelIdleEmulationTimer();
      break;
    case EI_EVENT_DEVICE_RESUMED:
      LOG_DEBUG("device %s is resumed", ei_device_get_name(device));
      if (!m_isPrimary && m_isOnComputer) {
        ensureEmulating();
      }
      break;
    case EI_EVENT_KEYBOARD_MODIFIERS:
      LOG_VERBOSE("event: keyboard modifiers locked=0x%x", ei_event_keyboard_get_xkb_mods_locked(event));
      m_keyState->updateLockedModifiers(ei_event_keyboard_get_xkb_mods_locked(event));
      break;

    // events below are for a receiver context (barriers)
    case EI_EVENT_FRAME:
      break;
    case EI_EVENT_DEVICE_START_EMULATING:
      LOG_DEBUG("device %s started emulating", ei_device_get_name(device));
      break;
    case EI_EVENT_DEVICE_STOP_EMULATING:
      LOG_DEBUG("device %s stopped emulating", ei_device_get_name(device));
      break;
    case EI_EVENT_KEYBOARD_KEY:
      onKeyEvent(event);
      break;
    case EI_EVENT_BUTTON_BUTTON:
      onButtonEvent(event);
      break;
    case EI_EVENT_POINTER_MOTION:
      onMotionEvent(event);
      break;
    case EI_EVENT_POINTER_MOTION_ABSOLUTE:
      onAbsMotionEvent(event);
      break;
    case EI_EVENT_TOUCH_UP:
      break;
    case EI_EVENT_TOUCH_MOTION:
      break;
    case EI_EVENT_TOUCH_DOWN:
      break;
    case EI_EVENT_SCROLL_DELTA:
      onPointerScrollEvent(event);
      break;
    case EI_EVENT_SCROLL_DISCRETE:
      onPointerScrollDiscreteEvent(event);
      break;
    case EI_EVENT_SCROLL_STOP:
    case EI_EVENT_SCROLL_CANCEL:
      break;
    default:
      break;
    }
    ei_event_unref(event);
  }
}

void EiComputer::updateButtons()
{
  // libei relies on the EIS implementation to keep our button count correct,
  // and the held buttons cannot be polled, so resyncing means assuming that
  // everything is released.
  m_buttons.reset();
}

IKeyState *EiComputer::getKeyState() const
{
  return m_keyState;
}

std::string EiComputer::getSecureInputApp() const
{
  throw std::runtime_error("get security input app not implemented");
}

EiComputer::HotKeyItem::HotKeyItem(std::uint32_t mask, std::uint32_t id) : mask(mask), id(id)
{
  // Todo: Implement
}

EiComputer::HotKeySet::HotKeySet(KeyID key) : m_id(key)
{
  // Todo: Implement
}

bool EiComputer::HotKeySet::removeById(std::uint32_t id)
{
  for (auto it = m_set.begin(); it != m_set.end(); ++it) {
    if (it->id == id) {
      m_set.erase(it);
      return true;
    }
  }
  return false;
}

void EiComputer::HotKeySet::addItem(HotKeyItem item)
{
  m_set.push_back(item);
}

std::uint32_t EiComputer::HotKeySet::findByMask(std::uint32_t mask) const
{
  for (const auto &item : m_set) {
    if (item.mask == mask) {
      return item.id;
    }
  }
  return 0;
}

#ifdef HAVE_LIBPORTAL_SHORTCUTS
const std::vector<PortalGlobalShortcuts::HotKey> EiComputer::HotKeySet::getPortalHotKeys() const
{
  std::vector<PortalGlobalShortcuts::HotKey> portalHotKeys;
  portalHotKeys.reserve(m_set.size());

  for (const auto &item : m_set) {
    portalHotKeys.push_back({
        .id = item.id,
        .key = m_id,
        .mask = item.mask,
    });
  }
  return portalHotKeys;
}
#endif

} // namespace deskflow
