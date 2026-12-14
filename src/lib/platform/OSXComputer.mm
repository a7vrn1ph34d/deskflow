/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025 - 2026 Deskflow Developers
 * SPDX-FileCopyrightText: (C) 2012 - 2016 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2004 Chris Schoeneman
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "platform/OSXComputer.h"

#include "arch/Arch.h"
#include "arch/ArchException.h"
#include "base/Event.h"
#include "base/EventQueue.h"
#include "base/IEventQueue.h"
#include "base/Log.h"
#include "base/TMethodJob.h"
#include "client/Client.h"
#include "common/ExitCodes.h"
#include "common/Settings.h"
#include "deskflow/ClientApp.h"
#include "deskflow/Clipboard.h"
#include "deskflow/DisplayInvalidException.h"
#include "deskflow/KeyMap.h"
#include "mt/CondVar.h"
#include "mt/Lock.h"
#include "mt/Mutex.h"
#include "mt/Thread.h"
#include "platform/OSXClipboard.h"
#include "platform/OSXEventQueueBuffer.h"
#include "platform/OSXKeyRemap.h"
#include "platform/OSXKeyState.h"
#include "platform/OSXMediaKeySupport.h"
#include "platform/OSXPasteboardPeeker.h"
#include "deskflow/ClipboardSync.h"
#include "platform/OSXPasteboardSync.h"
#include "platform/OSXScreenSaver.h"
#include "deskflow/TouchFrame.h"
#include "base/ThreadPriority.h"
#include "platform/CursorBalance.h"
#include "deskflow/OptionTypes.h"

#include <QGuiApplication>
#include <QStyleHints>

#include <AppKit/NSEvent.h>
#include <AppKit/NSTouch.h>
#include <AppKit/NSWorkspace.h>
#include <AppKit/NSRunningApplication.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <dlfcn.h>
#include <unistd.h>
#include <AvailabilityMacros.h>
#include <IOKit/hidsystem/event_status_driver.h>
#include <dispatch/dispatch.h>
#include <libproc.h>
#include <mach-o/dyld.h>
#include <math.h>

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

// The following creates a section that tells Mac OS X
// that it is OK to let us inject input in the login screen.
// Just the name of the section is important, not its contents.
__attribute__((used)) __attribute__((section("__CGPreLoginApp,__cgpreloginapp"))) static const char magic_section[] =
    "";
////////////////////////////////////////////////////////////

// This isn't in any Apple SDK that I know of as of yet.
enum
{
  kDeskflowEventMouseScroll = 11,
  kDeskflowMouseScrollAxisX = 'saxx',
  kDeskflowMouseScrollAxisY = 'saxy'
};

static const double kCarbonLoopWaitTimeout = 10.0;

// Synthetic mouse button and drag events require event numbers on macOS 27 and later.
static inline bool needsEventNumber()
{
  return NSProcessInfo.processInfo.operatingSystemVersion.majorVersion >= 27;
}

int getSecureInputEventPID();
std::string getProcessName(int pid);

// TODO: upgrade deprecated function usage in these functions.
void setZeroSuppressionInterval();

namespace {
// fork: private CGEvent fields of gesture events (same numbers as Hammerspoon's
// hs.eventtap.event.properties; checked on macOS 27 with Options+ zoom:
// 113 is the per-event magnification, +zoom in / -zoom out; 132 the phase).
constexpr CGEventType kCGEventGesture = static_cast<CGEventType>(29);
constexpr CGEventField kCGEventGestureHIDType = static_cast<CGEventField>(110);
constexpr CGEventField kCGEventGestureZoomValue = static_cast<CGEventField>(113);
constexpr CGEventField kCGEventGesturePhase = static_cast<CGEventField>(132);
constexpr int64_t kGestureHIDTypeZoom = 8;
constexpr int64_t kGesturePhaseBegan = 1;
constexpr int64_t kGesturePhaseEnded = 4;
constexpr int64_t kGesturePhaseCancelled = 8;
} // namespace
void avoidSupression();
void logCursorVisibility();
std::string frontAppName();
void avoidHesitatingCursor();

//
// OSXComputer
//

bool OSXComputer::s_testedForGHOM = false;
bool OSXComputer::s_hasGHOM = false;

OSXComputer::OSXComputer(IEventQueue *events, bool isPrimary, bool enableLangSync)
    : PlatformComputer(events),
      m_isPrimary(isPrimary),
      m_isOnComputer(m_isPrimary),
      m_cursorPosValid(false),
      MouseButtonEventMap(NumButtonIDs),
      m_cursorHidden(false),
      m_keyState(nullptr),
      m_sequenceNumber(0),
      m_screensaver(nullptr),
      m_screensaverNotify(false),
      m_ownClipboard(false),
      m_clipboardTimer(nullptr),
      m_axTimer(nullptr),
      m_hiddenWindow(nullptr),
      m_userInputWindow(nullptr),
      m_switchEventHandlerRef(0),
      m_pmMutex(new Mutex),
      m_pmWatchThread(nullptr),
      m_pmThreadReady(new CondVar<bool>(m_pmMutex, false)),
      m_pmRootPort(0),
      m_activeModifierHotKey(0),
      m_activeModifierHotKeyMask(0),
      m_eventTapPort(nullptr),
      m_eventTapRLSR(nullptr),
      m_lastClickTime(0),
      m_clickState(1),
      m_lastSingleClickXCursor(0),
      m_lastSingleClickYCursor(0),
      m_events(events),
      m_impl(nullptr)
{
  m_displayID = CGMainDisplayID();
  if (!updateComputerShape(m_displayID, 0)) {
    throw DisplayInvalidException("failed to initialize computer shape");
  }

  try {
    m_screensaver = new OSXScreenSaver(m_events, getEventTarget());
    m_keyState = new OSXKeyState(m_events, AppUtil::instance().getKeyboardLayoutList(), enableLangSync);

    if (Settings::value(Settings::Core::PreventSleep).toBool()) {
      m_powerManager.disableSleep();
    }

    // only needed when running as a server.
    if (m_isPrimary) {
      // we can't pass options to show the dialog, this must be done by the gui.
      if (!AXIsProcessTrusted()) {
        throw std::runtime_error("assistive devices does not trust this process, allow it in system settings.");
      }
      // fork: a previous run that ended while on a client may have left Caps Lock as F18
      deskflow::setCapsLockAsF18(false);
    }

    // install display manager notification handler
    CGDisplayRegisterReconfigurationCallback(displayReconfigurationCallback, this);

    // fork: cursor diagnostics - what else happens on this Mac while the pointer is
    // on a client (an app coming to the front, a Space change, screens sleeping)
    {
      NSNotificationCenter *nc = [[NSWorkspace sharedWorkspace] notificationCenter];
      NSMutableArray *observers = [[NSMutableArray alloc] init];
      OSXComputer *computer = this;
      auto watch = ^(NSNotificationName name, const char *what) {
        id o = [nc addObserverForName:name
                               object:nil
                                queue:nil
                           usingBlock:^(NSNotification *note) {
                             if (computer->m_isOnComputer) {
                               return;
                             }
                             NSRunningApplication *app = note.userInfo[NSWorkspaceApplicationKey];
                             LOG_INFO(
                                 "diag: while on a client: %s%s%s", what, app ? ": " : "",
                                 app ? (app.localizedName ? app.localizedName.UTF8String : "?") : ""
                             );
                             if (name == NSWorkspaceDidActivateApplicationNotification) {
                               computer->checkCursorAfterActivation(
                                   app && app.localizedName ? app.localizedName.UTF8String : "?"
                               );
                             }
                           }];
        [observers addObject:o];
      };
      watch(NSWorkspaceDidActivateApplicationNotification, "app came to the front");
      watch(NSWorkspaceActiveSpaceDidChangeNotification, "Space changed");
      watch(NSWorkspaceScreensDidSleepNotification, "screens went to sleep");
      watch(NSWorkspaceScreensDidWakeNotification, "screens woke");
      watch(NSWorkspaceSessionDidResignActiveNotification, "user session switched away");
      m_diagObservers = observers;
    }

    // install fast user switching event handler
    EventTypeSpec switchEventTypes[2];
    switchEventTypes[0].eventClass = kEventClassSystem;
    switchEventTypes[0].eventKind = kEventSystemUserSessionDeactivated;
    switchEventTypes[1].eventClass = kEventClassSystem;
    switchEventTypes[1].eventKind = kEventSystemUserSessionActivated;
    EventHandlerUPP switchEventHandler = NewEventHandlerUPP(userSwitchCallback);
    InstallApplicationEventHandler(switchEventHandler, 2, switchEventTypes, this, &m_switchEventHandlerRef);
    DisposeEventHandlerUPP(switchEventHandler);

    constructMouseButtonEventMap();

    // watch for requests to sleep
    m_events->addHandler(EventTypes::OsxComputerConfirmSleep, getEventTarget(), [this](const auto &e) {
      handleConfirmSleep(e);
    });

    // create thread for monitoring system power state.
    *m_pmThreadReady = false;
    m_carbonLoopMutex = new Mutex();
    m_carbonLoopReady = new CondVar<bool>(m_carbonLoopMutex, false);
    LOG_DEBUG("starting watchSystemPowerThread");
    m_pmWatchThread = new Thread(new TMethodJob<OSXComputer>(this, &OSXComputer::watchSystemPowerThread));
  } catch (...) {
    m_events->removeHandler(EventTypes::OsxComputerConfirmSleep, getEventTarget());
    if (m_switchEventHandlerRef != 0) {
      RemoveEventHandler(m_switchEventHandlerRef);
    }

    CGDisplayRemoveReconfigurationCallback(displayReconfigurationCallback, this);

    delete m_keyState;
    delete m_screensaver;
    throw;
  }

  // install event handlers
  m_events->addHandler(EventTypes::System, m_events->getSystemTarget(), [this](const auto &e) {
    handleSystemEvent(e);
  });

  // install the platform event queue
  m_events->adoptBuffer(new OSXEventQueueBuffer(m_events));

  // fork: trackpad touches for clients that replay them
  if (m_isPrimary) {
    startTouchCapture();
  }
}

OSXComputer::~OSXComputer()
{
  { // fork: delayed cursor checks still queued must not touch this object
    std::lock_guard<std::mutex> lock(m_cursorAlive->mutex);
    m_cursorAlive->alive = false;
  }
  stopTouchCapture(); // fork
  disable();

  m_events->adoptBuffer(nullptr);
  m_events->removeHandler(EventTypes::System, m_events->getSystemTarget());

  if (m_pmWatchThread) {
    // make sure the thread has setup the runloop.
    {
      Lock lock(m_pmMutex);
      while (!(bool)*m_pmThreadReady) {
        m_pmThreadReady->wait();
      }
    }

    // now exit the thread's runloop and wait for it to exit
    LOG_DEBUG("stopping watchSystemPowerThread");
    CFRunLoopStop(m_pmRunloop);
    m_pmWatchThread->wait();
    delete m_pmWatchThread;
    m_pmWatchThread = nullptr;
  }
  delete m_pmThreadReady;
  delete m_pmMutex;

  m_events->removeHandler(EventTypes::OsxComputerConfirmSleep, getEventTarget());

  RemoveEventHandler(m_switchEventHandlerRef);

  CGDisplayRemoveReconfigurationCallback(displayReconfigurationCallback, this);

  if (m_diagObservers) { // fork: cursor diagnostics
    NSMutableArray *observers = (NSMutableArray *)m_diagObservers;
    for (id o in observers) {
      [[[NSWorkspace sharedWorkspace] notificationCenter] removeObserver:o];
    }
    [observers release];
    m_diagObservers = nullptr;
  }

  delete m_keyState;
  delete m_screensaver;

  delete m_carbonLoopMutex;
  delete m_carbonLoopReady;
}

void *OSXComputer::getEventTarget() const
{
  return const_cast<OSXComputer *>(this);
}

bool OSXComputer::getClipboard(ClipboardID, IClipboard *dst) const
{
  Clipboard::copy(dst, &m_pasteboard);
  return true;
}

void OSXComputer::getShape(int32_t &x, int32_t &y, int32_t &w, int32_t &h) const
{
  x = m_x;
  y = m_y;
  w = m_w;
  h = m_h;
}

void OSXComputer::getCursorPos(int32_t &x, int32_t &y) const
{
  CGEventRef event = CGEventCreate(nullptr);
  CGPoint mouse = CGEventGetLocation(event);
  x = mouse.x;
  y = mouse.y;
  m_cursorPosValid = true;
  m_xCursor = x;
  m_yCursor = y;
  CFRelease(event);
}

void OSXComputer::reconfigure(uint32_t activeSides)
{
  const static auto sidesText = sidesMaskToString(activeSides);
  LOG_DEBUG("active sides: %s (0x%02x)", sidesText.c_str(), activeSides);
  m_activeSides = activeSides;
}

uint32_t OSXComputer::activeSides()
{
  return m_activeSides;
}

void OSXComputer::warpCursor(int32_t x, int32_t y)
{
  if (m_eventTapRunLoop && CFRunLoopGetCurrent() != m_eventTapRunLoop) {
    CFRunLoopPerformBlock(m_eventTapRunLoop, kCFRunLoopDefaultMode, ^{
      warpCursor(x, y);
    });
    CFRunLoopWakeUp(m_eventTapRunLoop);
    return;
  }

  // move cursor without generating events
  CGPoint pos;
  pos.x = x;
  pos.y = y;
  CGWarpMouseCursorPosition(pos);

  // save new cursor position
  m_xCursor = x;
  m_yCursor = y;
  m_cursorPosValid = true;
}

void OSXComputer::fakeInputBegin()
{
  // FIXME -- not implemented
}

void OSXComputer::fakeInputEnd()
{
  // FIXME -- not implemented
}

int32_t OSXComputer::getJumpZoneSize() const
{
  return 1;
}

bool OSXComputer::isAnyMouseButtonDown(uint32_t &buttonID) const
{
  if (m_buttonState.test(0)) {
    buttonID = kButtonLeft;
    return true;
  }

  return (GetCurrentButtonState() != 0);
}

void OSXComputer::getCursorCenter(int32_t &x, int32_t &y) const
{
  x = m_xCenter;
  y = m_yCenter;
}

uint32_t OSXComputer::registerHotKey(KeyID key, KeyModifierMask mask)
{
  // get mac virtual key and modifier mask matching deskflow key and mask
  uint32_t macKey, macMask;
  if (!m_keyState->mapDeskflowHotKeyToMac(key, mask, macKey, macMask)) {
    LOG_DEBUG("could not map hotkey id=%04x mask=%04x", key, mask);
    return 0;
  }

  // choose hotkey id
  uint32_t id;
  if (!m_oldHotKeyIDs.empty()) {
    id = m_oldHotKeyIDs.back();
    m_oldHotKeyIDs.pop_back();
  } else {
    id = m_hotKeys.size() + 1;
  }

  // if this hot key has modifiers only then we'll handle it specially
  EventHotKeyRef ref = nullptr;
  bool okay;
  if (key == kKeyNone) {
    if (m_modifierHotKeys.count(mask) > 0) {
      // already registered
      okay = false;
    } else {
      m_modifierHotKeys[mask] = id;
      okay = true;
    }
  } else {
    EventHotKeyID hkid = {'SNRG', (uint32_t)id};
    OSStatus status = RegisterEventHotKey(macKey, macMask, hkid, GetApplicationEventTarget(), 0, &ref);
    okay = (status == noErr);
    m_hotKeyToIDMap[HotKeyItem(macKey, macMask)] = id;
  }

  if (!okay) {
    m_oldHotKeyIDs.push_back(id);
    m_hotKeyToIDMap.erase(HotKeyItem(macKey, macMask));
    LOG_WARN(
        "failed to register hotkey %s (id=%04x mask=%04x)", deskflow::KeyMap::formatKey(key, mask).c_str(), key, mask
    );
    return 0;
  }

  m_hotKeys.try_emplace(id, HotKeyItem(ref, macKey, macMask));

  LOG_DEBUG(
      "registered hotkey %s (id=%04x mask=%04x) as id=%d", deskflow::KeyMap::formatKey(key, mask).c_str(), key, mask, id
  );
  return id;
}

void OSXComputer::unregisterHotKey(uint32_t id)
{
  // look up hotkey
  HotKeyMap::iterator i = m_hotKeys.find(id);
  if (i == m_hotKeys.end()) {
    return;
  }

  // unregister with OS
  bool okay;
  if (i->second.getRef() != nullptr) {
    okay = (UnregisterEventHotKey(i->second.getRef()) == noErr);
  } else {
    okay = false;
    // XXX -- this is inefficient
    for (ModifierHotKeyMap::iterator j = m_modifierHotKeys.begin(); j != m_modifierHotKeys.end(); ++j) {
      if (j->second == id) {
        m_modifierHotKeys.erase(j);
        okay = true;
        break;
      }
    }
  }
  if (!okay) {
    LOG_WARN("failed to unregister hotkey id=%d", id);
  } else {
    LOG_DEBUG("unregistered hotkey id=%d", id);
  }

  // discard hot key from map and record old id for reuse
  m_hotKeyToIDMap.erase(i->second);
  m_hotKeys.erase(i);
  m_oldHotKeyIDs.push_back(id);
  if (m_activeModifierHotKey == id) {
    m_activeModifierHotKey = 0;
    m_activeModifierHotKeyMask = 0;
  }
}

void OSXComputer::constructMouseButtonEventMap()
{
  const CGEventType source[NumButtonIDs][3] = {
      {kCGEventLeftMouseUp, kCGEventLeftMouseDragged, kCGEventLeftMouseDown},
      {kCGEventRightMouseUp, kCGEventRightMouseDragged, kCGEventRightMouseDown},
      {kCGEventOtherMouseUp, kCGEventOtherMouseDragged, kCGEventOtherMouseDown},
      {kCGEventOtherMouseUp, kCGEventOtherMouseDragged, kCGEventOtherMouseDown},
      {kCGEventOtherMouseUp, kCGEventOtherMouseDragged, kCGEventOtherMouseDown},
      {kCGEventOtherMouseUp, kCGEventOtherMouseDragged, kCGEventOtherMouseDown}
  };

  for (uint16_t button = 0; button < NumButtonIDs; button++) {
    MouseButtonEventMapType new_map;
    for (uint16_t state = (uint32_t)kMouseButtonUp; state < kMouseButtonStateMax; state++) {
      CGEventType curEvent = source[button][state];
      new_map[state] = curEvent;
    }
    MouseButtonEventMap[button] = new_map;
  }
}

void OSXComputer::postMouseEvent(CGPoint &pos) const
{
  // check if cursor position is valid on the client display configuration
  // stkamp@users.sourceforge.net
  CGDisplayCount displayCount = 0;
  CGGetDisplaysWithPoint(pos, 0, nullptr, &displayCount);
  if (displayCount == 0) {
    // cursor position invalid - clamp to bounds of last valid display.
    // find the last valid display using the last cursor position.
    displayCount = 0;
    CGDirectDisplayID displayID;
    CGGetDisplaysWithPoint(CGPointMake(m_xCursor, m_yCursor), 1, &displayID, &displayCount);
    if (displayCount != 0) {
      CGRect displayRect = CGDisplayBounds(displayID);
      if (pos.x < displayRect.origin.x) {
        pos.x = displayRect.origin.x;
      } else if (pos.x > displayRect.origin.x + displayRect.size.width - 1) {
        pos.x = displayRect.origin.x + displayRect.size.width - 1;
      }
      if (pos.y < displayRect.origin.y) {
        pos.y = displayRect.origin.y;
      } else if (pos.y > displayRect.origin.y + displayRect.size.height - 1) {
        pos.y = displayRect.origin.y + displayRect.size.height - 1;
      }
    }
  }

  CGEventType type = kCGEventMouseMoved;

  int8_t button = m_buttonState.getFirstButtonDown();
  if (button != -1) {
    MouseButtonEventMapType thisButtonType = MouseButtonEventMap[button];
    type = thisButtonType[kMouseButtonDragged];
  }

  CGEventRef event = CGEventCreateMouseEvent(nullptr, type, pos, static_cast<CGMouseButton>(button));

  if (button != -1 && needsEventNumber()) {
    CGEventSetIntegerValueField(event, kCGMouseEventNumber, m_mouseEventNumber);
  }

  // Dragging events also need the click state
  CGEventSetIntegerValueField(event, kCGMouseEventClickState, m_clickState);

  // Fix for sticky keys
  CGEventFlags modifiers = m_keyState->getModifierStateAsOSXFlags();
  CGEventSetFlags(event, modifiers);

  // Set movement deltas to fix issues with certain 3D programs
  SInt64 deltaX = pos.x;
  deltaX -= m_xCursor;

  SInt64 deltaY = pos.y;
  deltaY -= m_yCursor;

  CGEventSetIntegerValueField(event, kCGMouseEventDeltaX, deltaX);
  CGEventSetIntegerValueField(event, kCGMouseEventDeltaY, deltaY);

  double deltaFX = deltaX;
  double deltaFY = deltaY;

  CGEventSetDoubleValueField(event, kCGMouseEventDeltaX, deltaFX);
  CGEventSetDoubleValueField(event, kCGMouseEventDeltaY, deltaFY);

  CGEventPost(kCGHIDEventTap, event);

  CFRelease(event);
}

void OSXComputer::fakeMouseButton(ButtonID id, bool press)
{
  // Buttons are indexed from one, but the button down array is indexed from zero
  uint32_t index = mapDeskflowButtonToMac(id) - kButtonLeft;
  if (index >= NumButtonIDs) {
    return;
  }

  CGPoint pos;
  if (!m_cursorPosValid) {
    int32_t x, y;
    getCursorPos(x, y);
  }
  pos.x = m_xCursor;
  pos.y = m_yCursor;

  // variable used to detect mouse coordinate differences between
  // old & new mouse clicks. Used in double click detection.
  int32_t xDiff = m_xCursor - m_lastSingleClickXCursor;
  int32_t yDiff = m_yCursor - m_lastSingleClickYCursor;
  double diff = sqrt(xDiff * xDiff + yDiff * yDiff);
  // max sqrt(x^2 + y^2) difference allowed to double click
  // since we don't have double click distance in NX APIs
  // we define our own defaults.
  const double maxDiff = sqrt(2) + 0.0001;

  double clickTime = [NSEvent doubleClickInterval];

  // As long as the click is within the time window and distance window
  // increase clickState (double click, triple click, etc)
  // This will allow for higher than triple click but the quartz documenation
  // does not specify that this should be limited to triple click
  if (press) {
    if ((Arch::time() - m_lastClickTime) <= clickTime && diff <= maxDiff) {
      m_clickState++;
    } else {
      m_clickState = 1;
    }

    m_lastClickTime = Arch::time();
  }

  if (m_clickState == 1) {
    m_lastSingleClickXCursor = m_xCursor;
    m_lastSingleClickYCursor = m_yCursor;
  }

  EMouseButtonState state = press ? kMouseButtonDown : kMouseButtonUp;

  LOG_VERBOSE("faking mouse button id: %d press: %s", index, press ? "pressed" : "released");

  MouseButtonEventMapType thisButtonMap = MouseButtonEventMap[index];
  CGEventType type = thisButtonMap[state];

  CGEventRef event = CGEventCreateMouseEvent(nullptr, type, pos, static_cast<CGMouseButton>(index));

  if (needsEventNumber()) {
    if (press) {
      if (m_mouseEventNumber == 0) {
        // For some unknown reason, the first click event number must be unique and greater (but in the same ballpark)
        // than the last event number used by the system.
        m_mouseEventNumber =
            CGEventSourceCounterForEventType(kCGEventSourceStateHIDSystemState, kCGEventLeftMouseDown) +
            CGEventSourceCounterForEventType(kCGEventSourceStateHIDSystemState, kCGEventRightMouseDown) +
            CGEventSourceCounterForEventType(kCGEventSourceStateHIDSystemState, kCGEventOtherMouseDown);
      }
      ++m_mouseEventNumber;
    }
    CGEventSetIntegerValueField(event, kCGMouseEventNumber, m_mouseEventNumber);
  }

  CGEventSetIntegerValueField(event, kCGMouseEventClickState, m_clickState);

  // Fix for sticky keys
  CGEventFlags modifiers = m_keyState->getModifierStateAsOSXFlags();
  CGEventSetFlags(event, modifiers);

  m_buttonState.set(index, state);
  CGEventPost(kCGHIDEventTap, event);

  CFRelease(event);
}

void OSXComputer::fakeMouseMove(int32_t x, int32_t y)
{
  // synthesize event
  CGPoint pos;
  pos.x = x;
  pos.y = y;
  postMouseEvent(pos);

  // save new cursor position
  m_xCursor = static_cast<int32_t>(pos.x);
  m_yCursor = static_cast<int32_t>(pos.y);
  m_cursorPosValid = true;
}

void OSXComputer::fakeMouseRelativeMove(int32_t dx, int32_t dy) const
{
  // OS X does not appear to have a fake relative mouse move function.
  // simulate it by getting the current mouse position and adding to
  // that.  this can yield the wrong answer but there's not much else
  // we can do.

  // get current position
  CGEventRef event = CGEventCreate(nullptr);
  CGPoint oldPos = CGEventGetLocation(event);
  CFRelease(event);

  // synthesize event
  CGPoint pos;
  m_xCursor = static_cast<int32_t>(oldPos.x);
  m_yCursor = static_cast<int32_t>(oldPos.y);
  pos.x = oldPos.x + dx;
  pos.y = oldPos.y + dy;
  postMouseEvent(pos);

  // we now assume we don't know the current cursor position
  m_cursorPosValid = false;
}

void OSXComputer::fakeMouseWheel(ScrollDelta delta) const
{
  if (delta.x != 0 || delta.y != 0) {
    // use server's acceleration with a little boost since other platforms
    // take one wheel step as a larger step than the mac does.
    delta = applyScrollModifier(
        {static_cast<int32_t>(3.0 * delta.x / s_scrollDelta), static_cast<int32_t>(3.0 * delta.y / s_scrollDelta)}
    );
    // create a scroll event, post it and release it.  not sure if kCGScrollEventUnitLine
    // is the right choice here over kCGScrollEventUnitPixel
    CGEventRef scrollEvent = CGEventCreateScrollWheelEvent(nullptr, kCGScrollEventUnitLine, 2, delta.y, delta.x);

    // Fix for sticky keys
    CGEventFlags modifiers = m_keyState->getModifierStateAsOSXFlags();
    CGEventSetFlags(scrollEvent, modifiers);

    CGEventPost(kCGHIDEventTap, scrollEvent);
    CFRelease(scrollEvent);
  }
}

void OSXComputer::showCursor()
{
  LOG_DEBUG("showing cursor");

  CFStringRef propertyString = CFStringCreateWithCString(nullptr, "SetsCursorInBackground", kCFStringEncodingMacRoman);

  CGSSetConnectionProperty(_CGSDefaultConnection(), _CGSDefaultConnection(), propertyString, kCFBooleanTrue);

  CFRelease(propertyString);

  // fork (2026-12-11): while on a client the cursor may have been hidden more
  // than once (rehideCursorIfShown), and whether macOS kept counting those hides
  // is not known, so show until it is visible, never more often than we hid.
  // ensureCursorShownAfterEnter() looks again a little later.
  CGError error = kCGErrorSuccess;
  {
    std::lock_guard<std::mutex> lock(m_cursorMutex);
    const int hides = m_cursorHides;
    const int shows = deskflow::cursor::showAfterHides(
        hides,
        [&] {
          error = CGDisplayShowCursor(m_displayID);
          return error == kCGErrorSuccess;
        },
        [] { return bool(CGCursorIsVisible()); }
    );
    if (hides > 1 || shows > 1) {
      LOG_INFO(
          "cursor: %d hide(s) since leave, %d show(s) made it %s", hides, shows,
          CGCursorIsVisible() ? "visible" : "not visible yet"
      );
    }
    m_showBudget = std::max(0, hides - shows);
    m_cursorHides = 0;
  }
  if (error != kCGErrorSuccess) {
    LOG_ERR("failed to show cursor, error=%d", error);
  }

  // appears to fix "mouse randomly not showing" bug
  CGAssociateMouseAndMouseCursorPosition(true);

  logCursorVisibility();

  m_cursorHidden = false;
}

void OSXComputer::hideCursor()
{
  LOG_DEBUG("hiding cursor");

  CFStringRef propertyString = CFStringCreateWithCString(nullptr, "SetsCursorInBackground", kCFStringEncodingMacRoman);

  CGSSetConnectionProperty(_CGSDefaultConnection(), _CGSDefaultConnection(), propertyString, kCFBooleanTrue);

  CFRelease(propertyString);

  CGError error;
  {
    std::lock_guard<std::mutex> lock(m_cursorMutex); // fork: see showCursor()
    error = CGDisplayHideCursor(m_displayID);
    if (error == kCGErrorSuccess) {
      ++m_cursorHides;
    }
    m_showBudget = 0; // a delayed check from an earlier enter must not undo this
    m_rehides = 0;
    m_rehideFailed = {};
  }
  if (error != kCGErrorSuccess) {
    LOG_ERR("failed to hide cursor, error=%d", error);
  }

  // appears to fix "mouse randomly not hiding" bug
  CGAssociateMouseAndMouseCursorPosition(true);

  logCursorVisibility();

  m_cursorHidden = true;
}

// fork (2026-12-11): the cursor of this computer showing (and moving) while the
// pointer is on a client. Cause, from research/cursor-probe run 2: whenever
// another app comes to the front, macOS shows a cursor that a background
// process (us) had hidden; leave() hid it only once. So while on a client hide
// it again each time it shows: right after an app activation (NSWorkspace
// notification) and, for activations that are not reported, on the next local
// mouse move. Every hide that worked is counted so enter() can answer it.
void OSXComputer::rehideCursorIfShown(const char *trigger)
{
  if (!m_isPrimary || m_isOnComputer || !CGCursorIsVisible()) {
    return;
  }
  const auto now = std::chrono::steady_clock::now();
  std::lock_guard<std::mutex> lock(m_cursorMutex);
  if (m_isOnComputer || !CGCursorIsVisible()) {
    return; // enter() came first, or another trigger already hid it
  }
  // a hide that did not take: do not stack more on every mouse move
  if (m_rehideFailed != std::chrono::steady_clock::time_point{} && now - m_rehideFailed < std::chrono::milliseconds(250)) {
    return;
  }
  CFStringRef propertyString = CFStringCreateWithCString(nullptr, "SetsCursorInBackground", kCFStringEncodingMacRoman);
  CGSSetConnectionProperty(_CGSDefaultConnection(), _CGSDefaultConnection(), propertyString, kCFBooleanTrue);
  CFRelease(propertyString);
  const CGError error = CGDisplayHideCursor(m_displayID);
  if (error == kCGErrorSuccess) {
    ++m_cursorHides;
    ++m_rehides;
  }
  const bool took = error == kCGErrorSuccess && !CGCursorIsVisible();
  m_rehideFailed = took ? std::chrono::steady_clock::time_point{} : now;
  LOG_INFO(
      "cursor: shown while on a client, hidden again (%s, error %d) after %s, %lld ms after leave, front app %s, "
      "re-hide %d since leave",
      took ? "took" : "still visible", error, trigger,
      (long long)std::chrono::duration_cast<std::chrono::milliseconds>(now - m_leaveTime).count(),
      frontAppName().c_str(), m_rehides
  );
}

// Runs fn on a background queue after ms, unless this computer is gone by then.
void OSXComputer::afterDelay(int ms, std::function<void()> fn)
{
  std::shared_ptr<CursorAlive> alive = m_cursorAlive;
  dispatch_after(
      dispatch_time(DISPATCH_TIME_NOW, int64_t(ms) * NSEC_PER_MSEC), dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0),
      ^{
        std::lock_guard<std::mutex> lock(alive->mutex);
        if (alive->alive) {
          fn();
        }
      }
  );
}

// The activation notification and the show it causes come in no fixed order
// (probe: shown 4-15 ms after the activation), and the user may not move the
// mouse on this computer for a while, so look now and a few more times shortly
// after. These are bounded one-shot checks, not a poll: no event says "macOS
// just showed the cursor".
void OSXComputer::checkCursorAfterActivation(const std::string &app)
{
  rehideCursorIfShown(("activation of " + app).c_str());
  for (const int ms : {30, 150, 500}) {
    afterDelay(ms, [this, app, ms] {
      rehideCursorIfShown(("activation of " + app + " +" + std::to_string(ms) + " ms").c_str());
    });
  }
}

// After enter() the cursor must end up visible. If it is still hidden a moment
// later (visibility can lag a show), show again, but only while we hid more
// often than we showed, so the hide count never goes below where we found it.
void OSXComputer::ensureCursorShownAfterEnter()
{
  for (const int ms : {100, 500}) {
    afterDelay(ms, [this, ms] {
      std::lock_guard<std::mutex> lock(m_cursorMutex);
      if (!m_isOnComputer || CGCursorIsVisible()) {
        return;
      }
      if (m_showBudget <= 0) {
        LOG_WARN("cursor: still not visible %d ms after the pointer came back, and every hide was answered", ms);
        return;
      }
      const CGError error = CGDisplayShowCursor(m_displayID);
      --m_showBudget;
      LOG_WARN(
          "cursor: still not visible %d ms after the pointer came back, showed once more (error %d): %s", ms, error,
          CGCursorIsVisible() ? "visible" : "still not visible"
      );
    });
  }
}

// fork (2026-12-11) diagnostics for "both screens show a moving pointer, clicks
// go to the client" (seen 11:25:24, Claude in front, right after a quick
// leave-enter-leave). While the cursor is on a client this computer's cursor
// must stay hidden and frozen where leave() put it. Checked on every local mouse
// move off this computer, nothing is changed (the cause is still unknown), and a
// line is logged only when the state changes, with how long it lasted.
void OSXComputer::diagCursorOffComputer()
{
  CGEventRef posEvent = CGEventCreate(nullptr);
  const CGPoint pos = CGEventGetLocation(posEvent);
  CFRelease(posEvent);
  const bool visible = CGCursorIsVisible();
  const bool follows = std::abs(pos.x - m_frozenPos.x) > 2 || std::abs(pos.y - m_frozenPos.y) > 2;
  const auto now = std::chrono::steady_clock::now();
  const bool bad = visible || follows;
  if (bad) {
    ++m_diagBadMoves;
  }
  if (visible == m_diagVisible && follows == m_diagFollows) {
    return;
  }
  const auto msSince = [now](std::chrono::steady_clock::time_point t) {
    return (long long)std::chrono::duration_cast<std::chrono::milliseconds>(now - t).count();
  };
  LOG_INFO(
      "diag: cursor while on a client: visible %s->%s, follows the mouse %s->%s, at %.0f,%.0f (frozen at %.0f,%.0f), "
      "%lld ms after leave, front app %s",
      m_diagVisible ? "yes" : "no", visible ? "yes" : "no", m_diagFollows ? "yes" : "no", follows ? "yes" : "no", pos.x,
      pos.y, m_frozenPos.x, m_frozenPos.y, msSince(m_leaveTime), frontAppName().c_str()
  );
  if (!bad) {
    LOG_INFO(
        "diag: cursor was wrong for %lld ms over %d mouse moves", msSince(m_diagBadSince), m_diagBadMoves
    );
    m_diagBadMoves = 0;
  } else if (!m_diagVisible && !m_diagFollows) {
    m_diagBadSince = now;
  }
  m_diagVisible = visible;
  m_diagFollows = follows;
}

void OSXComputer::diagCursorOnEnter()
{
  if (m_diagVisible || m_diagFollows) {
    LOG_INFO(
        "diag: cursor was still wrong (visible %s, follows the mouse %s) when the pointer came back, for %lld ms over %d "
        "mouse moves",
        m_diagVisible ? "yes" : "no", m_diagFollows ? "yes" : "no",
        (long long)std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - m_diagBadSince
        )
            .count(),
        m_diagBadMoves
    );
  }
  m_diagVisible = false;
  m_diagFollows = false;
  m_diagBadMoves = 0;
}

void OSXComputer::enable()
{
  // watch the clipboard. fork (clipboard v2): macOS has no pasteboard change
  // notification (NSPasteboard only exposes changeCount; Maccy polls it too),
  // so poll the change count -- one cheap integer read -- every 250 ms. The
  // contents are read only when it changed, on a background queue. Also checked
  // right away when the cursor leaves this computer.
  m_clipboardTimer = m_events->newTimer(0.25, nullptr);
  m_events->addHandler(EventTypes::Timer, m_clipboardTimer, [this](const auto &) { checkClipboards(); });

  m_axTimer = m_events->newTimer(1.0, nullptr);
  m_events->addHandler(EventTypes::Timer, m_axTimer, [this](const auto &) { checkAXPermissions(); });

  if (m_isPrimary) {
    // fork: started from a timer, i.e. from inside the event loop: the watch
    // adds events from the Qt main thread, which is only safe once the loop
    // runs (EventQueue::addEvent takes no lock before that)
    m_appearanceTimer = m_events->newOneShotTimer(0.001, nullptr);
    m_events->addHandler(EventTypes::Timer, m_appearanceTimer, [this](const auto &) { startAppearanceWatch(); });

    // FIXME -- start watching jump zones

    // kCGEventTapOptionDefault = 0x00000000 (Missing in 10.4, so specified literally)
    m_eventTapPort = CGEventTapCreate(
        kCGHIDEventTap, kCGHeadInsertEventTap, kCGEventTapOptionDefault, kCGEventMaskForAllEvents, handleCGInputEvent,
        this
    );
    // fork: see handleCGSessionEvent
    m_sessionTapPort = CGEventTapCreate(
        kCGSessionEventTap, kCGHeadInsertEventTap, kCGEventTapOptionDefault, kCGEventMaskForAllEvents,
        handleCGSessionEvent, this
    );
    if (m_sessionTapPort) {
      m_sessionTapRLSR = CFMachPortCreateRunLoopSource(kCFAllocatorDefault, m_sessionTapPort, 0);
    } else {
      LOG_WARN("failed to create the session event tap: programs that post input (Logi Options+) act on this computer");
    }
  } else {
    // FIXME -- prevent system from entering power save mode

    hideCursor();

    // warp the mouse to the cursor center
    fakeMouseMove(m_xCenter, m_yCenter);

    // there may be a better way to do this, but we register an event handler even if we're
    // not on the primary display (acting as a client). This way, if a local event comes in
    // (either keyboard or mouse), we can make sure to show the cursor if we've hidden it.
    m_eventTapPort = CGEventTapCreate(
        kCGHIDEventTap, kCGHeadInsertEventTap, kCGEventTapOptionDefault, kCGEventMaskForAllEvents,
        handleCGInputEventSecondary, this
    );
  }

  if (m_eventTapPort) {
    m_eventTapRLSR = CFMachPortCreateRunLoopSource(kCFAllocatorDefault, m_eventTapPort, 0);
    if (m_eventTapRLSR) {
      // Run the event tap on a dedicated thread with its own CFRunLoop so it fires
      // independently of whatever event loop the calling thread runs (e.g. QCoreApplication).
      // Use a semaphore to ensure m_eventTapRunLoop is set before enable() returns.
      auto sem = dispatch_semaphore_create(0);
      m_eventTapThread = std::thread([this, sem]() {
        deskflow::threadPriority::raiseCurrentThread("event tap"); // fork
        m_eventTapRunLoop = CFRunLoopGetCurrent();
        CFRunLoopAddSource(m_eventTapRunLoop, m_eventTapRLSR, kCFRunLoopDefaultMode);
        if (m_sessionTapRLSR) {
          CFRunLoopAddSource(m_eventTapRunLoop, m_sessionTapRLSR, kCFRunLoopDefaultMode);
        }
        dispatch_semaphore_signal(sem);
        CFRunLoopRun();
        if (m_sessionTapRLSR) {
          CFRunLoopRemoveSource(CFRunLoopGetCurrent(), m_sessionTapRLSR, kCFRunLoopDefaultMode);
        }
        CFRunLoopRemoveSource(CFRunLoopGetCurrent(), m_eventTapRLSR, kCFRunLoopDefaultMode);
        m_eventTapRunLoop = nullptr;
      });
      dispatch_semaphore_wait(sem, DISPATCH_TIME_FOREVER);
      dispatch_release(sem);
    } else {
      LOG_ERR("failed to create a CFRunLoopSourceRef for the quartz event tap");
    }
  } else {
    LOG_ERR("failed to create quartz event tap");
  }
}

// fork: the system appearance comes from Qt (QStyleHints::colorScheme, which
// the cocoa platform plugin keeps current). QStyleHints belongs to the Qt
// main thread, so the current value is read there and the change signal is
// delivered there (context object qApp); both only add an event for the
// event loop thread. The closures hold the event queue and the target
// address, never this object: one that runs late adds an event nobody
// handles.
struct OSXComputer::AppearanceWatch
{
  std::mutex mutex;
  bool stopped = false;
  QMetaObject::Connection connection;

  static void post(IEventQueue *events, void *target, Qt::ColorScheme scheme)
  {
    uint32_t appearance = kServerAppearanceUnknown;
    if (scheme == Qt::ColorScheme::Light) {
      appearance = kServerAppearanceLight;
    } else if (scheme == Qt::ColorScheme::Dark) {
      appearance = kServerAppearanceDark;
    }
    LOG_INFO(
        "diag: system appearance is %s", appearance == kServerAppearanceLight  ? "light"
                                         : appearance == kServerAppearanceDark ? "dark"
                                                                               : "unknown (not sent)"
    );
    if (appearance != kServerAppearanceUnknown) {
      events->addEvent(
          Event(EventTypes::PrimaryComputerAppearance, target, IPrimaryComputer::AppearanceInfo::alloc(appearance))
      );
    }
  }
};

void OSXComputer::startAppearanceWatch()
{
  if (m_appearanceTimer != nullptr) {
    m_events->removeHandler(EventTypes::Timer, m_appearanceTimer);
    m_events->deleteTimer(m_appearanceTimer);
    m_appearanceTimer = nullptr;
  }
  auto *app = qobject_cast<QGuiApplication *>(QCoreApplication::instance());
  if (app == nullptr || m_appearanceWatch) {
    return; // no Qt GUI application (a unit test), or already watching
  }
  m_appearanceWatch = std::make_shared<AppearanceWatch>();
  IEventQueue *events = m_events;
  void *target = getEventTarget();
  QMetaObject::invokeMethod(
      app,
      [watch = m_appearanceWatch, events, target]() {
        std::scoped_lock lock{watch->mutex};
        if (watch->stopped) {
          return;
        }
        const QStyleHints *hints = QGuiApplication::styleHints();
        watch->connection =
            QObject::connect(hints, &QStyleHints::colorSchemeChanged, qApp, [events, target](Qt::ColorScheme scheme) {
              AppearanceWatch::post(events, target, scheme);
            });
        AppearanceWatch::post(events, target, hints->colorScheme());
      },
      Qt::QueuedConnection
  );
}

void OSXComputer::stopAppearanceWatch()
{
  if (m_appearanceTimer != nullptr) {
    m_events->removeHandler(EventTypes::Timer, m_appearanceTimer);
    m_events->deleteTimer(m_appearanceTimer);
    m_appearanceTimer = nullptr;
  }
  if (auto watch = std::move(m_appearanceWatch)) {
    m_appearanceWatch.reset();
    std::scoped_lock lock{watch->mutex};
    watch->stopped = true;
    QObject::disconnect(watch->connection);
  }
}

void OSXComputer::disable()
{
  stopAppearanceWatch(); // fork
  showCursor();

  // FIXME -- stop watching jump zones, stop capturing input

  if (m_eventTapRunLoop) {
    CFRunLoopStop(m_eventTapRunLoop);
  }
  if (m_eventTapThread.joinable()) {
    m_eventTapThread.join();
  }

  if (m_eventTapRLSR) {
    CFRelease(m_eventTapRLSR);
    m_eventTapRLSR = nullptr;
  }

  // fork
  if (m_sessionTapRLSR) {
    CFRelease(m_sessionTapRLSR);
    m_sessionTapRLSR = nullptr;
  }
  if (m_sessionTapPort) {
    CGEventTapEnable(m_sessionTapPort, false);
    CFMachPortInvalidate(m_sessionTapPort);
    CFRelease(m_sessionTapPort);
    m_sessionTapPort = nullptr;
  }

  if (m_eventTapPort) {
    CGEventTapEnable(m_eventTapPort, false);
    CFMachPortInvalidate(m_eventTapPort);
    CFRelease(m_eventTapPort);
    m_eventTapPort = nullptr;
  }
  // FIXME -- allow system to enter power saving mode

  if (m_clipboardTimer != nullptr) {
    m_events->removeHandler(EventTypes::Timer, m_clipboardTimer);
    m_events->deleteTimer(m_clipboardTimer);
    m_clipboardTimer = nullptr;
  }

  if (m_axTimer != nullptr) {
    m_events->removeHandler(EventTypes::Timer, m_axTimer);
    m_events->deleteTimer(m_axTimer);
    m_axTimer = nullptr;
  }

  // fork: never leave macOS without its system shortcuts, or with Caps Lock as F18
  if (m_isPrimary) {
    setGlobalHotKeysEnabled(true);
    deskflow::setCapsLockAsF18(false);
  }

  m_isOnComputer = m_isPrimary;
}

void OSXComputer::enter()
{
  m_isOnComputer = true;
  showCursor();

  if (m_isPrimary) {
    diagCursorOnEnter();
    ensureCursorShownAfterEnter();
    // re-couple the mouse to the cursor, undoing the capture from leave()
    CGAssociateMouseAndMouseCursorPosition(true);
    setZeroSuppressionInterval();

    // fork: give macOS its system shortcuts back (see leave())
    setGlobalHotKeysEnabled(true);
    // fork: Caps Lock is Caps Lock again (see leave())
    deskflow::setCapsLockAsF18(false);
    // fork: the releases of posted keys sent as clicks now go to macOS (onSyntheticKey)
    m_syntheticAsButton.clear();
  } else {
    // reset buttons
    m_buttonState.reset();

    const auto result = IOPMAssertionDeclareUserActivity(
        CFSTR("Deskflow client entry"), kIOPMUserActiveLocal, &m_userActivityAssertionID
    );
    if (result != kIOReturnSuccess) {
      LOG_WARN("failed to declare user activity: %d", result);
    }

    avoidSupression();
  }
}

bool OSXComputer::canLeave()
{
  return true;
}

void OSXComputer::leave()
{
  // fork (clipboard v2): share a just-copied clipboard without waiting for the next poll
  checkClipboards();

  hideCursor();

  if (m_isPrimary) {
    avoidHesitatingCursor();

    // capture the mouse: freeze the cursor so no local app sees motion while on
    // a client (onMouseMove reads raw deltas instead). must follow hideCursor(),
    // which re-associates. re-coupled in enter()/disable().
    CGAssociateMouseAndMouseCursorPosition(false);
    {
      CGEventRef now = CGEventCreate(nullptr);
      m_frozenPos = CGEventGetLocation(now);
      CFRelease(now);
    }
    m_leaveTime = std::chrono::steady_clock::now();
    m_diagVisible = false;
    m_diagFollows = false;
    m_diagBadMoves = 0;
    LOG_INFO(
        "diag: leave: cursor hidden (still visible: %s), frozen at %.0f,%.0f, front app %s",
        CGCursorIsVisible() ? "yes" : "no", m_frozenPos.x, m_frozenPos.y, frontAppName().c_str()
    );

    // fork: while on a client, macOS must not act on its own system shortcuts
    // (Control+arrows switch Spaces, Mission Control, Spotlight, ...): the
    // WindowServer matches them before any event tap, so they never reached the
    // client. Synergy did this until 2009 (commented out in e69caf4d8). The mode
    // belongs to our WindowServer connection, so it reverts if we exit or crash.
    setGlobalHotKeysEnabled(false);
    moveSessionTapToFront();

    // fork: Caps Lock reaches the client as F18 (server/capsLockAsF18, see OSXKeyRemap)
    if (Settings::value(Settings::Server::CapsLockAsF18).toBool())
      deskflow::setCapsLockAsF18(true);
  }

  // now off computer
  m_isOnComputer = false;
}

bool OSXComputer::setClipboard(ClipboardID, const IClipboard *src)
{
  if (src != nullptr) {
    LOG_DEBUG("setting clipboard");
    Clipboard::copy(&m_pasteboard, src);
    // fork (clipboard v2): our own write is not a new clipboard to share
    m_clipboardOwnWrite = deskflow::osx::pasteboardChangeCount();
  }
  return true;
}

void OSXComputer::checkClipboards()
{
  LOG_VERBOSE("checking clipboard");
  const long changeCount = deskflow::osx::pasteboardChangeCount();
  if (changeCount == m_clipboardChangeCount) {
    return;
  }
  m_clipboardChangeCount = changeCount;

  // keep the Carbon pasteboard reference (old protocol) current
  m_pasteboard.synchronize();
  if (changeCount == m_clipboardOwnWrite) {
    LOG_DEBUG("clipboard changed by us");
    return;
  }

  LOG_DEBUG("clipboard changed");
  sendClipboardEvent(EventTypes::ClipboardGrabbed, kClipboardClipboard);
  sendClipboardEvent(EventTypes::ClipboardGrabbed, kClipboardSelection);
  readClipboardItemAsync(changeCount);
}

void OSXComputer::setClipboardItem(ClipboardItemPtr item)
{
  // fork (clipboard v2): straight to NSPasteboard, every rep as copied; our
  // own write is not a new clipboard to share
  if (item) {
    m_clipboardOwnWrite = deskflow::osx::writePasteboardItem(*item);
  }
}

void OSXComputer::readClipboardItemAsync(long changeCount)
{
  // fork (clipboard v2): reading can take a while (an app rendering a promised
  // image, TIFF -> PNG), so it never runs on the thread that handles input
  if (m_clipboardQueue == nullptr) {
    m_clipboardQueue = dispatch_queue_create("org.deskflow.clipboard", DISPATCH_QUEUE_SERIAL);
  }
  IEventQueue *events = m_events;
  void *target = getEventTarget();
  dispatch_async(static_cast<dispatch_queue_t>(m_clipboardQueue), ^{
    const auto start = std::chrono::steady_clock::now();
    long readCount = 0;
    auto item = deskflow::osx::readPasteboardItem(readCount);
    if (readCount != changeCount || deskflow::osx::pasteboardChangeCount() != readCount) {
      // changed again meanwhile; the next check reads the newer contents
      return;
    }
    if (!item) {
      LOG_INFO("diag: pasteboard changed, but holds nothing that is shared (types not in the table)");
      return;
    }
    const auto ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    LOG_INFO("diag: pasteboard read in %lld ms: %s", (long long)ms, item->describe().c_str());
    events->addEvent(Event(EventTypes::ClipboardItemReady, target, new ClipboardItemEventData(std::move(item))));
  });
}

void OSXComputer::openScreensaver(bool notify)
{
  m_screensaverNotify = notify;
  if (!m_screensaverNotify) {
    m_screensaver->disable();
  }
}

void OSXComputer::closeScreensaver()
{
  if (!m_screensaverNotify) {
    m_screensaver->enable();
  }
}

void OSXComputer::screensaver(bool activate)
{
  if (activate) {
    m_screensaver->activate();
  } else {
    m_screensaver->deactivate();
  }
}

void OSXComputer::resetOptions()
{
  // no options
}

void OSXComputer::setOptions(const OptionsList &)
{
  // no options
}

void OSXComputer::setSequenceNumber(uint32_t seqNum)
{
  m_sequenceNumber = seqNum;
}

bool OSXComputer::isPrimary() const
{
  return m_isPrimary;
}

void OSXComputer::sendEvent(EventTypes type, void *data) const
{
  m_events->addEvent(Event(type, getEventTarget(), data));
}

void OSXComputer::sendClipboardEvent(EventTypes type, ClipboardID id) const
{
  ClipboardInfo *info = (ClipboardInfo *)malloc(sizeof(ClipboardInfo));
  info->m_id = id;
  info->m_sequenceNumber = m_sequenceNumber;
  sendEvent(type, info);
}

void OSXComputer::handleSystemEvent(const Event &event)
{
  EventRef *carbonEvent = static_cast<EventRef *>(event.getData());
  assert(carbonEvent != nullptr);

  uint32_t eventClass = GetEventClass(*carbonEvent);

  switch (eventClass) {
  case kEventClassMouse:
    switch (GetEventKind(*carbonEvent)) {
    case kDeskflowEventMouseScroll: {
      OSStatus r;
      long xScroll;
      long yScroll;

      // get scroll amount
      r = GetEventParameter(
          *carbonEvent, kDeskflowMouseScrollAxisX, typeSInt32, nullptr, sizeof(xScroll), nullptr, &xScroll
      );
      if (r != noErr) {
        xScroll = 0;
      }
      r = GetEventParameter(
          *carbonEvent, kDeskflowMouseScrollAxisY, typeSInt32, nullptr, sizeof(yScroll), nullptr, &yScroll
      );
      if (r != noErr) {
        yScroll = 0;
      }

      if (xScroll != 0 || yScroll != 0) {
        onMouseWheel(-mapScrollWheelToDeskflow(xScroll), mapScrollWheelToDeskflow(yScroll));
      }
    }
    }
    break;

  case kEventClassKeyboard:
    switch (GetEventKind(*carbonEvent)) {
    case kEventHotKeyPressed:
    case kEventHotKeyReleased:
      onHotKey(*carbonEvent);
      break;
    }

    break;

  case kEventClassWindow:
    // 2nd param was formerly GetWindowEventTarget(m_userInputWindow) which is 32-bit only,
    // however as m_userInputWindow is never initialized to anything we can take advantage of
    // the fact that GetWindowEventTarget(nullptr) == nullptr
    SendEventToEventTarget(*carbonEvent, nullptr);
    switch (GetEventKind(*carbonEvent)) {
    case kEventWindowActivated:
      LOG_VERBOSE("window activated");
      break;

    case kEventWindowDeactivated:
      LOG_VERBOSE("window deactivated");
      break;

    case kEventWindowFocusAcquired:
      LOG_VERBOSE("focus acquired");
      break;

    case kEventWindowFocusRelinquish:
      LOG_VERBOSE("focus released");
      break;
    }
    break;

  default:
    SendEventToEventTarget(*carbonEvent, GetEventDispatcherTarget());
    break;
  }
}

bool OSXComputer::onMouseMove(CGEventRef event)
{
  if (m_isOnComputer) {
    // motion on primary computer.  the event may have been queued a while, so
    // query the live cursor position rather than the stale event position.
    CGEventRef posEvent = CGEventCreate(NULL);
    CGPoint pos = CGEventGetLocation(posEvent);
    CFRelease(posEvent);
    CGFloat mx = pos.x;
    CGFloat my = pos.y;

    LOG_VERBOSE("mouse move %+f,%+f", mx, my);

    CGFloat x = mx - m_xCursor;
    CGFloat y = my - m_yCursor;

    if ((x == 0 && y == 0) || (mx == m_xCenter && mx == m_yCenter)) {
      return true;
    }

    m_xCursor = (int32_t)mx;
    m_yCursor = (int32_t)my;

    sendEvent(EventTypes::PrimaryComputerMotionOnPrimary, MotionInfo::alloc(m_xCursor, m_yCursor));
  } else {
    // motion on secondary computer.  the cursor is frozen (see leave()), so read
    // raw deltas from the event instead of diffing position.
    int32_t dx = (int32_t)CGEventGetIntegerValueField(event, kCGMouseEventDeltaX);
    int32_t dy = (int32_t)CGEventGetIntegerValueField(event, kCGMouseEventDeltaY);

    LOG_VERBOSE("mouse delta %+d,%+d", dx, dy);

    if (dx != 0 || dy != 0) {
      sendEvent(EventTypes::PrimaryComputerMotionOnSecondary, MotionInfo::alloc(dx, dy));
    }
  }

  return true;
}

bool OSXComputer::onMouseButton(bool pressed, uint16_t macButton)
{
  // Buttons 2 and 3 are inverted on the mac
  ButtonID button = mapMacButtonToDeskflow(macButton);

  if (pressed) {
    LOG_VERBOSE("event: button press button=%d", button);
    if (button != kButtonNone) {
      KeyModifierMask mask = m_keyState->getActiveModifiers();
      sendEvent(EventTypes::PrimaryComputerButtonDown, ButtonInfo::alloc(button, mask));
    }
  } else {
    LOG_VERBOSE("event: button release button=%d", button);
    if (button != kButtonNone) {
      KeyModifierMask mask = m_keyState->getActiveModifiers();
      sendEvent(EventTypes::PrimaryComputerButtonUp, ButtonInfo::alloc(button, mask));
    }
  }

  return true;
}

bool OSXComputer::onScrollEvent(CGEventRef event)
{
  // fork: trackpads, the Magic Mouse and Logi Options+ "smooth scrolling" send
  // continuous (pixel-precise) scroll events. Their integer line delta is 0 for
  // most events and 1 now and then, which upstream turned into whole 120-unit
  // notches, so two-finger scrolling on the client was jerky or did nothing.
  // For continuous events use the fractional line delta instead (16.16 fixed
  // point, already accelerated by macOS, momentum phase included) and send it in
  // v120 units, carrying the rounding remainder over to the next event.
  // Discrete wheel events keep the upstream behaviour.
  // fork: trackpad scrolling has a scroll or momentum phase; mice never do.
  // The server drops it for clients that replay touch frames instead.
  const bool trackpad = CGEventGetIntegerValueField(event, kCGScrollWheelEventScrollPhase) != 0 ||
                        CGEventGetIntegerValueField(event, kCGScrollWheelEventMomentumPhase) != 0;
  if (CGEventGetIntegerValueField(event, kCGScrollWheelEventIsContinuous) == 0) {
    m_scrollRemX = m_scrollRemY = 0.0;
    return onMouseWheel(
        mapScrollWheelToDeskflow(CGEventGetIntegerValueField(event, kCGScrollWheelEventDeltaAxis2)),
        mapScrollWheelToDeskflow(CGEventGetIntegerValueField(event, kCGScrollWheelEventDeltaAxis1))
    );
  }
  // One client wheel notch (120) per s_linesPerNotch macOS scroll lines; tune
  // the overall speed on the client with yScrollScale / xScrollScale.
  static const double s_linesPerNotch = 3.0;
  m_scrollRemX += CGEventGetDoubleValueField(event, kCGScrollWheelEventFixedPtDeltaAxis2) * 120.0 / s_linesPerNotch;
  m_scrollRemY += CGEventGetDoubleValueField(event, kCGScrollWheelEventFixedPtDeltaAxis1) * 120.0 / s_linesPerNotch;
  const auto x = static_cast<int32_t>(m_scrollRemX);
  const auto y = static_cast<int32_t>(m_scrollRemY);
  m_scrollRemX -= x;
  m_scrollRemY -= y;
  if (x == 0 && y == 0) {
    return true;
  }
  if (trackpad) {
    LOG_VERBOSE("event: trackpad wheel delta=%+d,%+d", x, y);
    sendEvent(EventTypes::PrimaryComputerTrackpadWheel, WheelInfo::alloc(x, y));
    return true;
  }
  return onMouseWheel(x, y);
}

// fork: MultitouchSupport (private framework, stable since macOS 10.5 and used
// by BetterTouchTool, MiddleClick, ...). NSEventTypeGesture events carry no
// touches while the cursor is on another computer (it is hidden and not over
// any window), so read the raw contacts instead.
namespace {
struct MTPoint
{
  float x;
  float y;
};
struct MTVector
{
  MTPoint pos;
  MTPoint vel;
};
struct MTFinger // 96 bytes on arm64/x86_64 (checked by research/gesture-probe)
{
  int32_t frame;
  double timestamp;
  int32_t identifier;
  int32_t state; // 3 make touch, 4 touching, 5 break touch, 7 out of range
  int32_t fingerId;
  int32_t handId;
  MTVector normalized;
  float size;
  int32_t zero1;
  float angle;
  float majorAxis;
  float minorAxis;
  MTVector mm;
  int32_t zero2[2];
  float zDensity;
};
static_assert(sizeof(MTFinger) == 96, "MultitouchSupport finger layout changed");

using MTContactCallback = int (*)(void *device, MTFinger *fingers, int count, double timestamp, int frame);
using MTDeviceCreateListFn = CFArrayRef (*)();
using MTRegisterFn = void (*)(void *, MTContactCallback);
using MTDeviceStartFn = int32_t (*)(void *, int32_t);
using MTDeviceStopFn = int32_t (*)(void *);
using MTDimensionsFn = int32_t (*)(void *, int32_t *, int32_t *);

struct MTApi
{
  bool loaded = false;
  MTDeviceCreateListFn createList = nullptr;
  MTRegisterFn registerCb = nullptr;
  MTRegisterFn unregisterCb = nullptr;
  MTDeviceStartFn start = nullptr;
  MTDeviceStopFn stop = nullptr;
  MTDimensionsFn dimensions = nullptr;
};

MTApi &mtApi()
{
  static MTApi api = [] {
    MTApi a;
    void *h = dlopen("/System/Library/PrivateFrameworks/MultitouchSupport.framework/MultitouchSupport", RTLD_NOW);
    if (h == nullptr) {
      return a;
    }
    a.createList = reinterpret_cast<MTDeviceCreateListFn>(dlsym(h, "MTDeviceCreateList"));
    a.registerCb = reinterpret_cast<MTRegisterFn>(dlsym(h, "MTRegisterContactFrameCallback"));
    a.unregisterCb = reinterpret_cast<MTRegisterFn>(dlsym(h, "MTUnregisterContactFrameCallback"));
    a.start = reinterpret_cast<MTDeviceStartFn>(dlsym(h, "MTDeviceStart"));
    a.stop = reinterpret_cast<MTDeviceStopFn>(dlsym(h, "MTDeviceStop"));
    a.dimensions = reinterpret_cast<MTDimensionsFn>(dlsym(h, "MTDeviceGetSensorSurfaceDimensions"));
    a.loaded = a.createList && a.registerCb && a.unregisterCb && a.start && a.stop && a.dimensions;
    return a;
  }();
  return api;
}

std::atomic<OSXComputer *> s_touchComputer{nullptr};

int mtContactCallback(void *device, MTFinger *fingers, int count, double, int)
{
  OSXComputer *computer = s_touchComputer.load();
  if (computer == nullptr || fingers == nullptr) {
    return 0;
  }
  int32_t w = 0;
  int32_t h = 0;
  mtApi().dimensions(device, &w, &h); // 1/100 mm
  const int n = std::min(count, deskflow::touch::kMaxFingers * 2);
  std::array<int32_t, 10> ids{};
  std::array<bool, 10> touching{};
  std::array<float, 10> xs{};
  std::array<float, 10> ys{};
  for (int i = 0; i < n; ++i) {
    ids[i] = fingers[i].identifier;
    touching[i] = fingers[i].state == 3 || fingers[i].state == 4;
    xs[i] = fingers[i].normalized.pos.x;
    ys[i] = fingers[i].normalized.pos.y;
  }
  computer->onTouchContacts(n, ids.data(), touching.data(), xs.data(), ys.data(), w, h);
  return 0;
}
} // namespace

void OSXComputer::startTouchCapture()
{
  auto &api = mtApi();
  if (!api.loaded) {
    LOG_INFO("trackpad gestures unavailable: MultitouchSupport not found");
    return;
  }
  CFArrayRef devices = api.createList();
  if (devices == nullptr) {
    return;
  }
  m_mtDevices = devices;
  s_touchComputer.store(this);
  for (CFIndex i = 0; i < CFArrayGetCount(devices); ++i) {
    auto *device = const_cast<void *>(CFArrayGetValueAtIndex(devices, i));
    api.registerCb(device, mtContactCallback);
    api.start(device, 0);
  }
  LOG_INFO("trackpad gestures: reading %ld multitouch device(s)", (long)CFArrayGetCount(devices));
}

void OSXComputer::stopTouchCapture()
{
  if (m_mtDevices == nullptr) {
    return;
  }
  auto &api = mtApi();
  auto devices = static_cast<CFArrayRef>(m_mtDevices);
  for (CFIndex i = 0; i < CFArrayGetCount(devices); ++i) {
    auto *device = const_cast<void *>(CFArrayGetValueAtIndex(devices, i));
    api.unregisterCb(device, mtContactCallback);
    api.stop(device);
  }
  s_touchComputer.store(nullptr);
  CFRelease(devices);
  m_mtDevices = nullptr;
}

void OSXComputer::onTouchContacts(
    int count, const int32_t *ids, const bool *touching, const float *xs, const float *ys, int widthMm100,
    int heightMm100
)
{
  using deskflow::touch::kMaxFingers;
  if (m_isOnComputer) {
    if (m_touchActive || m_touchFingerId[0] >= 0 || m_touchFingerId[1] >= 0) {
      resetTouches();
    }
    m_zoomInSession = false;
    m_zoomArmed = false;
    m_zoomDragging = false;
    m_zoomLastTapEnd = -1.0;
    return;
  }
  m_touchWidthMm = widthMm100 / 100.0;
  m_touchHeightMm = heightMm100 / 100.0;

  std::array<bool, kMaxFingers> seen{};
  for (int c = 0; c < count; ++c) {
    if (!touching[c]) {
      continue;
    }
    int slot = -1;
    for (int i = 0; i < kMaxFingers && slot < 0; ++i) {
      if (m_touchFingerId[i] == ids[c]) {
        slot = i;
      }
    }
    for (int i = 0; i < kMaxFingers && slot < 0; ++i) {
      if (m_touchFingerId[i] < 0) {
        m_touchFingerId[i] = ids[c];
        m_touchStartValid[i] = false;
        slot = i;
      }
    }
    if (slot < 0) {
      continue;
    }
    seen[slot] = true;
    m_touchX[slot] = xs[c];
    m_touchY[slot] = 1.0 - ys[c];
  }
  int fingerCount = 0;
  for (int i = 0; i < kMaxFingers; ++i) {
    if (!seen[i]) {
      m_touchFingerId[i] = -1;
      m_touchStartValid[i] = false;
    }
    m_touchDown[i] = seen[i];
    fingerCount += seen[i] ? 1 : 0;
  }

  if (fingerCount < 2) {
    if (m_touchActive) {
      m_touchDown.fill(false);
      sendTouchFrame(false);
      m_touchActive = false;
    }
    m_touchStartValid.fill(false);
    trackZoomGesture(fingerCount, 0.0);
    return;
  }

  double moved = 0.0;
  for (int i = 0; i < kMaxFingers; ++i) {
    if (!seen[i]) {
      continue;
    }
    if (!m_touchStartValid[i]) {
      m_touchStartValid[i] = true;
      m_touchStartX[i] = m_touchX[i];
      m_touchStartY[i] = m_touchY[i];
    }
    moved = std::max(
        moved, std::hypot(
                   (m_touchX[i] - m_touchStartX[i]) * m_touchWidthMm, (m_touchY[i] - m_touchStartY[i]) * m_touchHeightMm
               )
    );
  }
  trackZoomGesture(fingerCount, moved);
  if (m_zoomArmed) {
    return; // a possible zoom gesture: the client must not see a swipe
  }
  if (!m_touchActive) {
    // 2 mm: more than libinput's tap motion threshold (1.3 mm), so the client
    // never sees a tap: put the fingers down where they landed, then move.
    static const double s_touchStartMm = 2.0;
    if (moved < s_touchStartMm) {
      return;
    }
    m_zoomSessionMoved = std::max(m_zoomSessionMoved, 100.0); // forwarded: not a tap
    m_touchActive = true;
    sendTouchFrame(true);
  }
  sendTouchFrame(false);
}

void OSXComputer::trackZoomGesture(int fingerCount, double moved)
{
  static const double s_tapMaxSeconds = 0.3;
  static const double s_doubleTapGapSeconds = 0.4;
  static const double s_tapMaxMoveMm = 2.0;
  static const double s_mmPerDoubling = 20.0; // drag this far to double the zoom
  const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();

  if (fingerCount > 0 && !m_zoomInSession) {
    m_zoomInSession = true;
    m_zoomSessionStart = now;
    m_zoomSessionMaxFingers = 0;
    m_zoomSessionMoved = 0.0;
    m_zoomArmed = m_zoomLastTapEnd >= 0.0 && now - m_zoomLastTapEnd < s_doubleTapGapSeconds;
    m_zoomDragging = false;
    m_zoomStartY = -1.0;
    m_zoomLastRatio = 1.0;
  }
  if (!m_zoomInSession) {
    return;
  }
  m_zoomSessionMaxFingers = std::max(m_zoomSessionMaxFingers, fingerCount);
  m_zoomSessionMoved = std::max(m_zoomSessionMoved, moved);

  if (fingerCount == 0) {
    const bool tap = m_zoomSessionMaxFingers == 3 && now - m_zoomSessionStart < s_tapMaxSeconds &&
                     m_zoomSessionMoved < s_tapMaxMoveMm;
    if (m_zoomDragging) {
      sendScreenZoom(2, m_zoomLastRatio);
      m_zoomLastTapEnd = -1.0;
    } else if (m_zoomArmed && tap) {
      sendScreenZoom(0, 1.0);
      m_zoomLastTapEnd = -1.0;
    } else {
      m_zoomLastTapEnd = tap ? now : -1.0;
    }
    m_zoomInSession = false;
    m_zoomArmed = false;
    m_zoomDragging = false;
    return;
  }
  if (!m_zoomArmed) {
    return;
  }
  // second touch: give up if it is clearly not three fingers
  if (m_zoomSessionMaxFingers < 3 && moved >= s_tapMaxMoveMm) {
    m_zoomArmed = false;
    m_zoomLastTapEnd = -1.0;
    return;
  }
  // follow the centroid only while all fingers of the gesture are down
  if (fingerCount < 3 || fingerCount < m_zoomSessionMaxFingers) {
    return;
  }
  double cy = 0.0;
  int n = 0;
  for (int i = 0; i < deskflow::touch::kMaxFingers; ++i) {
    if (m_touchDown[i]) {
      cy += m_touchY[i] * m_touchHeightMm;
      ++n;
    }
  }
  cy /= n;
  if (m_zoomStartY < 0.0) {
    m_zoomStartY = cy;
    return;
  }
  if (!m_zoomDragging && std::abs(cy - m_zoomStartY) < s_tapMaxMoveMm) {
    return;
  }
  m_zoomDragging = true;
  // y grows downwards: dragging up zooms in
  const double ratio = std::pow(2.0, (m_zoomStartY - cy) / s_mmPerDoubling);
  if (std::abs(ratio / m_zoomLastRatio - 1.0) >= 0.01) {
    m_zoomLastRatio = ratio;
    sendScreenZoom(1, ratio);
  }
}

void OSXComputer::sendScreenZoom(uint8_t action, double ratio) const
{
  LOG_DEBUG("event: screen zoom action=%d ratio=%.3f", action, ratio);
  sendEvent(
      EventTypes::PrimaryComputerScreenZoom,
      ScreenZoomInfo::alloc(action, static_cast<int32_t>(std::lround(ratio * 1000.0)))
  );
}

void OSXComputer::sendTouchFrame(bool atStart) const
{
  using namespace deskflow::touch;
  std::array<uint32_t, kMaxFingers> fingers{};
  uint8_t count = 0;
  for (int i = 0; i < kMaxFingers; ++i) {
    if (!m_touchDown[i]) {
      continue;
    }
    fingers[count++] = atStart ? pack(i, m_touchStartX[i], m_touchStartY[i]) : pack(i, m_touchX[i], m_touchY[i]);
  }
  const auto mm100 = [](double mm) { return static_cast<uint16_t>(std::clamp(mm * 100.0, 0.0, 32767.0)); };
  LOG_VERBOSE("event: touch frame fingers=%d", count);
  sendEvent(
      EventTypes::PrimaryComputerTouch,
      TouchInfo::alloc(mm100(m_touchWidthMm), mm100(m_touchHeightMm), fingers.data(), count)
  );
}

void OSXComputer::sendBrightnessKey(bool up, bool down) const
{
  m_keyState->sendKeyEvent(
      getEventTarget(), down, false, up ? kKeyBrightnessUp : kKeyBrightnessDown, m_keyState->getActiveModifiers(), 1, 0
  );
}

void OSXComputer::moveSessionTapToFront()
{
  if (!m_sessionTapPort || !m_eventTapRunLoop) {
    return;
  }
  if (CFRunLoopGetCurrent() != m_eventTapRunLoop) {
    CFRunLoopPerformBlock(m_eventTapRunLoop, kCFRunLoopDefaultMode, ^{
      moveSessionTapToFront();
    });
    CFRunLoopWakeUp(m_eventTapRunLoop);
    return;
  }
  // taps are called newest first; find a filtering session tap of another
  // program that was added after ours
  const pid_t ownPid = getpid();
  uint32_t count = 0;
  CGGetEventTapList(0, nullptr, &count);
  std::vector<CGEventTapInformation> taps(count);
  CGGetEventTapList(count, taps.data(), &count);
  std::string ahead;
  for (uint32_t i = 0; i < count; ++i) {
    const auto &tap = taps[i];
    if (tap.tapPoint != kCGSessionEventTap || !tap.enabled || tap.options == kCGEventTapOptionListenOnly) {
      continue;
    }
    if (tap.tappingProcess == ownPid) {
      break;
    }
    if (tap.eventsOfInterest & CGEventMaskBit(kCGEventKeyDown)) {
      char name[64] = "";
      proc_name(tap.tappingProcess, name, sizeof(name));
      ahead = name;
      break;
    }
  }
  if (ahead.empty()) {
    return;
  }
  CFMachPortRef port = CGEventTapCreate(
      kCGSessionEventTap, kCGHeadInsertEventTap, kCGEventTapOptionDefault, kCGEventMaskForAllEvents,
      handleCGSessionEvent, this
  );
  CFRunLoopSourceRef source = port ? CFMachPortCreateRunLoopSource(kCFAllocatorDefault, port, 0) : nullptr;
  if (!source) {
    LOG_WARN("could not move the session event tap ahead of %s", ahead.c_str());
    if (port) {
      CFMachPortInvalidate(port);
      CFRelease(port);
    }
    return;
  }
  CFRunLoopAddSource(m_eventTapRunLoop, source, kCFRunLoopDefaultMode);
  CGEventTapEnable(m_sessionTapPort, false);
  CFRunLoopRemoveSource(m_eventTapRunLoop, m_sessionTapRLSR, kCFRunLoopDefaultMode);
  CFMachPortInvalidate(m_sessionTapPort);
  CFRelease(m_sessionTapRLSR);
  CFRelease(m_sessionTapPort);
  m_sessionTapPort = port;
  m_sessionTapRLSR = source;
  LOG_INFO("diag: session event tap moved ahead of %s", ahead.c_str());
}

void OSXComputer::onPostedZoomGesture(CGEventRef event)
{
  if (m_touchActive) {
    return; // a real trackpad gesture is being forwarded; don't mix fingers
  }
  const int64_t phase = CGEventGetIntegerValueField(event, kCGEventGesturePhase);
  if (phase == kGesturePhaseEnded || phase == kGesturePhaseCancelled) {
    if (m_pinchActive) {
      sendPinchFrame(false);
      m_pinchActive = false;
      LOG_INFO("diag: posted zoom gesture ended, pinch scale %.2f on the client", m_pinchScale);
    }
    return;
  }
  if (phase == kGesturePhaseBegan || !m_pinchActive) {
    m_pinchActive = true;
    m_pinchScale = 1.0;
    sendPinchFrame(true);
  }
  m_pinchScale = std::clamp(m_pinchScale * (1.0 + CGEventGetDoubleValueField(event, kCGEventGestureZoomValue)), 0.2, 3.5);
  sendPinchFrame(true);
}

void OSXComputer::sendPinchFrame(bool fingersDown) const
{
  // two fingers on a horizontal line through the pad centre, 27% of the pad
  // width apart at scale 1; the client's touchpad reads their distance ratio
  // as the pinch scale
  using namespace deskflow::touch;
  static constexpr double s_startSpacing = 0.27;
  std::array<uint32_t, kMaxFingers> fingers{};
  uint8_t count = 0;
  if (fingersDown) {
    const double half = s_startSpacing * m_pinchScale / 2.0;
    fingers[count++] = pack(0, 0.5 - half, 0.5);
    fingers[count++] = pack(1, 0.5 + half, 0.5);
  }
  const double widthMm = m_touchWidthMm > 0.0 ? m_touchWidthMm : 160.0;
  const double heightMm = m_touchHeightMm > 0.0 ? m_touchHeightMm : 100.0;
  const auto mm100 = [](double mm) { return static_cast<uint16_t>(std::clamp(mm * 100.0, 0.0, 32767.0)); };
  sendEvent(EventTypes::PrimaryComputerTouch, TouchInfo::alloc(mm100(widthMm), mm100(heightMm), fingers.data(), count));
}

void OSXComputer::resetTouches()
{
  m_touchFingerId.fill(-1);
  m_touchDown.fill(false);
  m_touchStartValid.fill(false);
  m_touchActive = false;
}

bool OSXComputer::onMouseWheel(int32_t xDelta, int32_t yDelta) const
{
  LOG_VERBOSE("event: button wheel delta=%+d,%+d", xDelta, yDelta);
  sendEvent(EventTypes::PrimaryComputerWheel, WheelInfo::alloc(xDelta, yDelta));
  return true;
}

void OSXComputer::displayReconfigurationCallback(
    CGDirectDisplayID displayID, CGDisplayChangeSummaryFlags flags, void *inUserData
)
{
  OSXComputer *computer = (OSXComputer *)inUserData;

  // Closing or opening the lid when an external monitor is
  // connected causes an kCGDisplayBeginConfigurationFlag event
  CGDisplayChangeSummaryFlags mask = kCGDisplayBeginConfigurationFlag | kCGDisplayMovedFlag | kCGDisplaySetModeFlag |
                                     kCGDisplayAddFlag | kCGDisplayRemoveFlag | kCGDisplayEnabledFlag |
                                     kCGDisplayDisabledFlag | kCGDisplayMirrorFlag | kCGDisplayUnMirrorFlag |
                                     kCGDisplayDesktopShapeChangedFlag;

  LOG_VERBOSE("event: display was reconfigured: %x %x %x", flags, mask, flags & mask);
  if (computer->m_isPrimary && !computer->m_isOnComputer) {
    LOG_INFO("diag: display %u reconfigured while on a client, flags 0x%x", displayID, flags); // fork: cursor diag
  }

  if (flags & mask) { /* Something actually did change */
    LOG_VERBOSE("event: computer changed shape; refreshing dimensions");
    if (!computer->updateComputerShape(displayID, flags)) {
      LOG_ERR("failed to update computer shape during display reconfiguration");
    }
  }
}

bool OSXComputer::onKey(CGEventRef event)
{
  CGEventType eventKind = CGEventGetType(event);

  // get the key and active modifiers
  uint32_t virtualKey = CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode);
  CGEventFlags macMask = CGEventGetFlags(event);
  LOG_VERBOSE("event: Key event kind: %d, keycode=%d", eventKind, virtualKey);

  // Special handling to track state of modifiers
  if (eventKind == kCGEventFlagsChanged) {
    // get old and new modifier state
    KeyModifierMask oldMask = getActiveModifiers();
    KeyModifierMask newMask = m_keyState->mapModifiersFromOSX(macMask);
    m_keyState->handleModifierKeys(getEventTarget(), oldMask, newMask);

    // if the current set of modifiers exactly matches a modifiers-only
    // hot key then generate a hot key down event.
    if (m_activeModifierHotKey == 0) {
      if (m_modifierHotKeys.count(newMask) > 0) {
        m_activeModifierHotKey = m_modifierHotKeys[newMask];
        m_activeModifierHotKeyMask = newMask;
        m_events->addEvent(
            Event(EventTypes::PrimaryComputerHotkeyDown, getEventTarget(), HotKeyInfo::alloc(m_activeModifierHotKey))
        );
      }
    }

    // if a modifiers-only hot key is active and should no longer be
    // then generate a hot key up event.
    else if (m_activeModifierHotKey != 0) {
      KeyModifierMask mask = (newMask & m_activeModifierHotKeyMask);
      if (mask != m_activeModifierHotKeyMask) {
        m_events->addEvent(
            Event(EventTypes::PrimaryComputerHotkeyUp, getEventTarget(), HotKeyInfo::alloc(m_activeModifierHotKey))
        );
        m_activeModifierHotKey = 0;
        m_activeModifierHotKeyMask = 0;
      }
    }

    return true;
  }

  // check for hot key
  HotKeyToIDMap::const_iterator i =
      m_hotKeyToIDMap.find(HotKeyItem(virtualKey, m_keyState->mapModifiersToCarbon(macMask) & 0xff00u));
  if (i != m_hotKeyToIDMap.end()) {
    uint32_t id = i->second;

    // determine event type
    EventTypes type;
    if (eventKind == kCGEventKeyDown) {
      type = EventTypes::PrimaryComputerHotkeyDown;
    } else if (eventKind == kCGEventKeyUp) {
      type = EventTypes::PrimaryComputerHotkeyUp;
    } else {
      return false;
    }

    m_events->addEvent(Event(type, getEventTarget(), HotKeyInfo::alloc(id)));

    return true;
  }

  // decode event type
  bool down = (eventKind == kCGEventKeyDown);
  bool up = (eventKind == kCGEventKeyUp);
  bool isRepeat = (CGEventGetIntegerValueField(event, kCGKeyboardEventAutorepeat) == 1);

  // map event to keys
  KeyModifierMask mask;
  OSXKeyState::KeyIDs keys;
  KeyButton button = m_keyState->mapKeyFromEvent(keys, &mask, event);
  if (button == 0) {
    return false;
  }

  // check for AltGr in mask.  if set we send neither the AltGr nor
  // the super modifiers to clients then remove AltGr before passing
  // the modifiers to onKey.
  KeyModifierMask sendMask = (mask & ~KeyModifierAltGr);
  if ((mask & KeyModifierAltGr) != 0) {
    sendMask &= ~KeyModifierSuper;
  }
  mask &= ~KeyModifierAltGr;

  // update button state
  if (down) {
    m_keyState->onKey(button, true, mask);
  } else if (up) {
    if (!m_keyState->isKeyDown(button)) {
      // up event for a dead key.  throw it away.
      return false;
    }
    m_keyState->onKey(button, false, mask);
  }

  // send key events
  for (OSXKeyState::KeyIDs::const_iterator i = keys.begin(); i != keys.end(); ++i) {
    m_keyState->sendKeyEvent(getEventTarget(), down, isRepeat, *i, sendMask, 1, button);
  }

  return true;
}

void OSXComputer::onMediaKey(CGEventRef event)
{
  KeyID keyID;
  bool down;
  bool isRepeat;

  if (!getMediaKeyEventInfo(event, &keyID, &down, &isRepeat)) {
    LOG_ERR("Failed to decode media key event");
    return;
  }

  LOG_VERBOSE("Media key event: keyID=0x%02x, %s, repeat=%s", keyID, (down ? "down" : "up"), (isRepeat ? "yes" : "no"));

  KeyButton button = 0;
  KeyModifierMask mask = m_keyState->getActiveModifiers();
  m_keyState->sendKeyEvent(getEventTarget(), down, isRepeat, keyID, mask, 1, button);
}

bool OSXComputer::onHotKey(EventRef event) const
{
  // get the hotkey id
  EventHotKeyID hkid;
  GetEventParameter(event, kEventParamDirectObject, typeEventHotKeyID, nullptr, sizeof(EventHotKeyID), nullptr, &hkid);
  uint32_t id = hkid.id;

  // determine event type
  EventTypes type;
  uint32_t eventKind = GetEventKind(event);
  if (eventKind == kEventHotKeyPressed) {
    type = EventTypes::PrimaryComputerHotkeyDown;
  } else if (eventKind == kEventHotKeyReleased) {
    type = EventTypes::PrimaryComputerHotkeyUp;
  } else {
    return false;
  }

  m_events->addEvent(Event(type, getEventTarget(), HotKeyInfo::alloc(id)));

  return true;
}

ButtonID OSXComputer::mapDeskflowButtonToMac(uint16_t button) const
{
  switch (button) {
  case 1:
    return kButtonLeft;
  case 2:
    return kMacButtonMiddle;
  case 3:
    return kMacButtonRight;
  case 4:
    return kButtonExtra0;
  case 5:
    return kButtonExtra1;
  default:
    return kButtonNone;
  }
}

ButtonID OSXComputer::mapMacButtonToDeskflow(uint16_t macButton) const
{
  switch (macButton) {
  case 1:
    return kButtonLeft;
  case 2:
    return kButtonRight;
  case 3:
    return kButtonMiddle;
  case 4:
    return kButtonExtra0;
  case 5:
    return kButtonExtra1;
  default:
    return kButtonNone;
  }
}

int32_t OSXComputer::mapScrollWheelToDeskflow(int32_t x) const
{
  // return accelerated scrolling
  double d = (1.0 + getScrollSpeed()) * x;
  return static_cast<int32_t>(120.0 * d);
}

double OSXComputer::getScrollSpeed() const
{
  double scaling = 0.0;

  CFPropertyListRef pref = ::CFPreferencesCopyValue(
      CFSTR("com.apple.scrollwheel.scaling"), kCFPreferencesAnyApplication, kCFPreferencesCurrentUser,
      kCFPreferencesAnyHost
  );
  if (pref != nullptr) {
    CFTypeID id = CFGetTypeID(pref);
    if (id == CFNumberGetTypeID()) {
      CFNumberRef value = static_cast<CFNumberRef>(pref);
      if (CFNumberGetValue(value, kCFNumberDoubleType, &scaling)) {
        if (scaling < 0.0) {
          scaling = 0.0;
        }
      }
    }
    CFRelease(pref);
  }

  return scaling;
}

void OSXComputer::updateButtons()
{
  uint32_t buttons = GetCurrentButtonState();

  m_buttonState.overwrite(buttons);
}

IKeyState *OSXComputer::getKeyState() const
{
  return m_keyState;
}

bool OSXComputer::updateComputerShape(const CGDirectDisplayID, const CGDisplayChangeSummaryFlags flags)
{
  return updateComputerShape();
}

bool OSXComputer::updateComputerShape()
{
  // get info for each display
  CGDisplayCount displayCount = 0;

  if (CGGetActiveDisplayList(0, nullptr, &displayCount) != CGDisplayNoErr) {
    return false;
  }

  if (displayCount == 0) {
    return false;
  }

  CGDirectDisplayID *displays = new CGDirectDisplayID[displayCount];
  if (displays == nullptr) {
    return false;
  }

  if (CGGetActiveDisplayList(displayCount, displays, &displayCount) != CGDisplayNoErr) {
    delete[] displays;
    return false;
  }

  // get smallest rect enclosing all display rects
  CGRect totalBounds = CGRectZero;
  for (CGDisplayCount i = 0; i < displayCount; ++i) {
    CGRect bounds = CGDisplayBounds(displays[i]);
    totalBounds = CGRectUnion(totalBounds, bounds);
  }

  // get shape of default computer
  m_x = (int32_t)totalBounds.origin.x;
  m_y = (int32_t)totalBounds.origin.y;
  m_w = (int32_t)totalBounds.size.width;
  m_h = (int32_t)totalBounds.size.height;

  // get center of default computer
  CGDirectDisplayID main = CGMainDisplayID();
  const CGRect rect = CGDisplayBounds(main);
  m_xCenter = (rect.origin.x + rect.size.width) / 2;
  m_yCenter = (rect.origin.y + rect.size.height) / 2;

  delete[] displays;
  // We want to notify the peer computer whether we are primary computer or not
  sendEvent(EventTypes::ComputerShapeChanged);

  LOG_DEBUG(
      "computer shape: center=%d,%d size=%dx%d on %u %s", m_x, m_y, m_w, m_h, displayCount,
      (displayCount == 1) ? "display" : "displays"
  );

  return true;
}

#pragma mark -

//
// FAST USER SWITCH NOTIFICATION SUPPORT
//
// OSXComputer::userSwitchCallback(void*)
//
// gets called if a fast user switch occurs
//

pascal OSStatus OSXComputer::userSwitchCallback(EventHandlerCallRef nextHandler, EventRef theEvent, void *inUserData)
{
  OSXComputer *computer = (OSXComputer *)inUserData;
  uint32_t kind = GetEventKind(theEvent);
  IEventQueue *events = computer->getEvents();

  if (kind == kEventSystemUserSessionDeactivated) {
    LOG_DEBUG("user session deactivated");
    events->addEvent(Event(EventTypes::ComputerSuspend, computer->getEventTarget()));
  } else if (kind == kEventSystemUserSessionActivated) {
    LOG_DEBUG("user session activated");
    events->addEvent(Event(EventTypes::ComputerResume, computer->getEventTarget()));
  }
  return (CallNextEventHandler(nextHandler, theEvent));
}

#pragma mark -

//
// SLEEP/WAKEUP NOTIFICATION SUPPORT
//
// OSXComputer::watchSystemPowerThread(void*)
//
// main of thread monitoring system power (sleep/wakup) using a CFRunLoop
//

void OSXComputer::watchSystemPowerThread(const void *)
{
  io_object_t notifier;
  IONotificationPortRef notificationPortRef;
  CFRunLoopSourceRef runloopSourceRef = 0;

  m_pmRunloop = CFRunLoopGetCurrent();
  // install system power change callback
  m_pmRootPort = IORegisterForSystemPower(this, &notificationPortRef, powerChangeCallback, &notifier);
  if (m_pmRootPort == 0) {
    LOG_WARN("IORegisterForSystemPower failed");
  } else {
    runloopSourceRef = IONotificationPortGetRunLoopSource(notificationPortRef);
    CFRunLoopAddSource(m_pmRunloop, runloopSourceRef, kCFRunLoopCommonModes);
  }

  // thread is ready
  {
    Lock lock(m_pmMutex);
    *m_pmThreadReady = true;
    m_pmThreadReady->signal();
  }

  // if we were unable to initialize then exit.  we must do this after
  // setting m_pmThreadReady to true otherwise the parent thread will
  // block waiting for it.
  if (m_pmRootPort == 0) {
    LOG_WARN("failed to init watchSystemPowerThread");
    return;
  }

  LOG_DEBUG("started watchSystemPowerThread");

  LOG_DEBUG("waiting for event loop");
  m_events->waitForReady();

  {
    Lock lockCarbon(m_carbonLoopMutex);
    if (*m_carbonLoopReady == false) {

      // we signalling carbon loop ready before starting
      // unless we know how to do it within the loop
      LOG_DEBUG("signalling carbon loop ready");

      *m_carbonLoopReady = true;
      m_carbonLoopReady->signal();
    }
  }

  // start the run loop
  LOG_DEBUG("starting carbon loop");
  CFRunLoopRun();
  LOG_DEBUG("carbon loop has stopped");

  // cleanup
  if (notificationPortRef) {
    CFRunLoopRemoveSource(m_pmRunloop, runloopSourceRef, kCFRunLoopDefaultMode);
    CFRunLoopSourceInvalidate(runloopSourceRef);
    CFRelease(runloopSourceRef);
  }

  Lock lock(m_pmMutex);
  IODeregisterForSystemPower(&notifier);
  m_pmRootPort = 0;
  LOG_DEBUG("stopped watchSystemPowerThread");
}

void OSXComputer::powerChangeCallback(void *refcon, io_service_t service, natural_t messageType, void *messageArg)
{
  ((OSXComputer *)refcon)->handlePowerChangeRequest(messageType, messageArg);
}

void OSXComputer::handlePowerChangeRequest(natural_t messageType, void *messageArg)
{
  // we've received a power change notification
  switch (messageType) {
  case kIOMessageSystemWillSleep:
    // OSXComputer has to handle this in the main thread so we have to
    // queue a confirm sleep event here.  we actually don't allow the
    // system to sleep until the event is handled.
    m_events->addEvent(
        Event(EventTypes::OsxComputerConfirmSleep, getEventTarget(), messageArg, Event::EventFlags::DontFreeData)
    );
    return;

  case kIOMessageSystemHasPoweredOn:
    LOG_DEBUG("system wakeup");
    m_events->addEvent(Event(EventTypes::ComputerResume, getEventTarget()));
    break;

  default:
    break;
  }

  Lock lock(m_pmMutex);
  if (m_pmRootPort != 0) {
    IOAllowPowerChange(m_pmRootPort, (long)messageArg);
  }
}

void OSXComputer::handleConfirmSleep(const Event &event)
{
  long messageArg = (long)event.getData();
  if (messageArg != 0) {
    Lock lock(m_pmMutex);
    if (m_pmRootPort != 0) {
      // deliver suspend event immediately.
      m_events->addEvent(
          Event(EventTypes::ComputerSuspend, getEventTarget(), nullptr, Event::EventFlags::DeliverImmediately)
      );

      LOG_DEBUG("system will sleep");
      IOAllowPowerChange(m_pmRootPort, messageArg);
    }
  }
}

bool OSXComputer::checkAXPermissions()
{
  if (AXIsProcessTrusted()) {
    return true;
  }
  LOG_CRIT("process is not trusted anymore, quitting");
  disable();
  App &app = App::instance();
  app.getEvents()->addEvent(Event(EventTypes::Quit, nullptr, new ExitEventData(s_exitFailed)));
  return false;
}

#pragma mark -

//
// GLOBAL HOTKEY OPERATING MODE SUPPORT (10.3)
//
// CoreGraphics private API (OSX 10.3)
// Source: http://ichiro.nnip.org/osx/Cocoa/GlobalHotkey.html
//
// fork: re-enabled 2026-12. The old NSAddressOfSymbol lookup stopped working in
// 10.5, which is why this block was compiled out; dlsym still finds the
// functions (checked on macOS 27). The mode belongs to our WindowServer
// connection, so macOS restores its shortcuts if Deskflow exits or crashes.
//

namespace {
using CGSConnection = int;
enum CGSGlobalHotKeyOperatingMode : int
{
  CGSGlobalHotKeyEnable = 0,
  CGSGlobalHotKeyDisable = 1,
};
using CGSDefaultConnection_t = CGSConnection (*)();
using CGSGetGlobalHotKeyOperatingMode_t = CGError (*)(CGSConnection, CGSGlobalHotKeyOperatingMode *);
using CGSSetGlobalHotKeyOperatingMode_t = CGError (*)(CGSConnection, CGSGlobalHotKeyOperatingMode);

CGSDefaultConnection_t s__CGSDefaultConnection = nullptr;
CGSGetGlobalHotKeyOperatingMode_t s_CGSGetGlobalHotKeyOperatingMode = nullptr;
CGSSetGlobalHotKeyOperatingMode_t s_CGSSetGlobalHotKeyOperatingMode = nullptr;
} // namespace

bool OSXComputer::isGlobalHotKeyOperatingModeAvailable()
{
  if (!s_testedForGHOM) {
    s_testedForGHOM = true;
    void *cg = dlopen("/System/Library/Frameworks/ApplicationServices.framework/ApplicationServices", RTLD_LAZY);
    if (cg != nullptr) {
      s__CGSDefaultConnection = reinterpret_cast<CGSDefaultConnection_t>(dlsym(cg, "_CGSDefaultConnection"));
      s_CGSGetGlobalHotKeyOperatingMode =
          reinterpret_cast<CGSGetGlobalHotKeyOperatingMode_t>(dlsym(cg, "CGSGetGlobalHotKeyOperatingMode"));
      s_CGSSetGlobalHotKeyOperatingMode =
          reinterpret_cast<CGSSetGlobalHotKeyOperatingMode_t>(dlsym(cg, "CGSSetGlobalHotKeyOperatingMode"));
    }
    s_hasGHOM =
        (s__CGSDefaultConnection != nullptr && s_CGSGetGlobalHotKeyOperatingMode != nullptr &&
         s_CGSSetGlobalHotKeyOperatingMode != nullptr);
    if (!s_hasGHOM) {
      LOG_WARN("cannot toggle macOS system shortcuts: CGSSetGlobalHotKeyOperatingMode unavailable");
    }
  }
  return s_hasGHOM;
}

void OSXComputer::setGlobalHotKeysEnabled(bool enabled)
{
  if (!isGlobalHotKeyOperatingModeAvailable()) {
    return;
  }
  const CGSConnection conn = s__CGSDefaultConnection();
  CGSGlobalHotKeyOperatingMode mode = CGSGlobalHotKeyEnable;
  s_CGSGetGlobalHotKeyOperatingMode(conn, &mode);
  if (enabled && mode == CGSGlobalHotKeyDisable) {
    s_CGSSetGlobalHotKeyOperatingMode(conn, CGSGlobalHotKeyEnable);
    LOG_INFO("diag: macOS system shortcuts on");
  } else if (!enabled && mode == CGSGlobalHotKeyEnable) {
    s_CGSSetGlobalHotKeyOperatingMode(conn, CGSGlobalHotKeyDisable);
    LOG_INFO("diag: macOS system shortcuts off while on a client");
  }
}

bool OSXComputer::getGlobalHotKeysEnabled()
{
  CGSGlobalHotKeyOperatingMode mode = CGSGlobalHotKeyEnable;
  if (isGlobalHotKeyOperatingModeAvailable()) {
    s_CGSGetGlobalHotKeyOperatingMode(s__CGSDefaultConnection(), &mode);
  }
  return mode == CGSGlobalHotKeyEnable;
}

//
// OSXComputer::HotKeyItem
//

OSXComputer::HotKeyItem::HotKeyItem(uint32_t keycode, uint32_t mask) : m_ref(nullptr), m_keycode(keycode), m_mask(mask)
{
  // do nothing
}

OSXComputer::HotKeyItem::HotKeyItem(EventHotKeyRef ref, uint32_t keycode, uint32_t mask)
    : m_ref(ref),
      m_keycode(keycode),
      m_mask(mask)
{
  // do nothing
}

EventHotKeyRef OSXComputer::HotKeyItem::getRef() const
{
  return m_ref;
}

bool OSXComputer::HotKeyItem::operator<(const HotKeyItem &x) const
{
  return (m_keycode < x.m_keycode || (m_keycode == x.m_keycode && m_mask < x.m_mask));
}

// Quartz event tap support for the secondary display. This makes sure that we
// will show the cursor if a local event comes in while deskflow has the cursor
// off the computer.
CGEventRef
OSXComputer::handleCGInputEventSecondary(CGEventTapProxy proxy, CGEventType type, CGEventRef event, void *refcon)
{
  // this fix is really screwing with the correct show/hide behavior. it
  // should be tested better before reintroducing.
  return event;

  OSXComputer *computer = (OSXComputer *)refcon;
  if (computer->m_cursorHidden && type == kCGEventMouseMoved) {

    CGPoint pos = CGEventGetLocation(event);
    if (pos.x != computer->m_xCenter || pos.y != computer->m_yCenter) {

      LOG_DEBUG("show cursor on secondary, type=%d pos=%d,%d", type, pos.x, pos.y);
      computer->showCursor();
    }
  }
  return event;
}

// Quartz event tap support
namespace {

// fork: a key worth naming in the diag log. Only shortcuts (Command, Control or
// Option held) and keys that type no text, so the log never records typing.
bool isShortcutLike(CGEventRef event)
{
  static const CGEventFlags s_shortcutMods = kCGEventFlagMaskControl | kCGEventFlagMaskAlternate | kCGEventFlagMaskCommand;
  if (((CGEventGetFlags(event) | CGEventSourceFlagsState(kCGEventSourceStateHIDSystemState)) & s_shortcutMods) != 0) {
    return true;
  }
  switch (CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode)) {
  case 0x24: // return
  case 0x30: // tab
  case 0x33: // delete
  case 0x35: // escape
  case 0x7B: // left
  case 0x7C: // right
  case 0x7D: // down
  case 0x7E: // up
    return true;
  default:
    return false;
  }
}

} // namespace

CGEventRef OSXComputer::handleCGInputEvent(CGEventTapProxy proxy, CGEventType type, CGEventRef event, void *refcon)
{
  OSXComputer *computer = (OSXComputer *)refcon;

  // fork: a key posted by a program at the HID level (Logi Options+ posts
  // the shortcut a mouse button is mapped to here) is not complete yet when
  // it passes this tap: Options+ adds the shortcut's modifiers in its own HID
  // tap, which comes after ours (the arrow for Control+Up passes here with no
  // Control). So let it go on; handleCGSessionEvent, at the head of the
  // session level, forwards it to the client and keeps it from macOS.
  // Hardware keys have no source pid.
  if (!computer->m_isOnComputer && computer->m_isPrimary && (type == kCGEventKeyDown || type == kCGEventKeyUp)) {
    static const int64_t s_ownPid = getpid();
    const int64_t pid = CGEventGetIntegerValueField(event, kCGEventSourceUnixProcessID);
    if (pid != 0 && pid != s_ownPid && computer->m_sessionTapPort != nullptr) {
      return event;
    }
    if (pid != 0 && pid != s_ownPid) {
      if (type == kCGEventKeyDown && isShortcutLike(event)) {
        LOG_INFO(
            "diag: HID-level posted key (key %lld, flags 0x%llx, HID state 0x%llx) from pid %lld went to the client",
            (long long)CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode),
            (unsigned long long)CGEventGetFlags(event),
            (unsigned long long)CGEventSourceFlagsState(kCGEventSourceStateHIDSystemState), (long long)pid
        );
      }
      computer->onSyntheticKey(event);
      return nullptr;
    }
  }

  // fork: Logi Options+ "zoom" (a mouse button held and dragged up/down) posts
  // magnify gesture events (NSEventTypeGesture, HID type 8). On a client they
  // become a pinch on the client's touchpad, as a trackpad pinch does.
  if (!computer->m_isOnComputer && computer->m_isPrimary && type == kCGEventGesture) {
    static const int64_t s_ownPid = getpid();
    const int64_t pid = CGEventGetIntegerValueField(event, kCGEventSourceUnixProcessID);
    if (pid != 0 && pid != s_ownPid && CGEventGetIntegerValueField(event, kCGEventGestureHIDType) == kGestureHIDTypeZoom) {
      computer->onPostedZoomGesture(event);
      return nullptr;
    }
  }

  switch (type) {
  case kCGEventLeftMouseDown:
  case kCGEventRightMouseDown:
  case kCGEventOtherMouseDown:
    computer->onMouseButton(true, CGEventGetIntegerValueField(event, kCGMouseEventButtonNumber) + 1);
    break;
  case kCGEventLeftMouseUp:
  case kCGEventRightMouseUp:
  case kCGEventOtherMouseUp:
    computer->onMouseButton(false, CGEventGetIntegerValueField(event, kCGMouseEventButtonNumber) + 1);
    break;
  case kCGEventLeftMouseDragged:
  case kCGEventRightMouseDragged:
  case kCGEventOtherMouseDragged:
  case kCGEventMouseMoved:
    // off-computer the cursor is frozen (see leave()), so fall through to consume
    // the move below instead of returning (leaking) it to local apps.
    computer->onMouseMove(event);
    if (!computer->m_isOnComputer && computer->m_isPrimary) {
      computer->diagCursorOffComputer();
      computer->rehideCursorIfShown("a mouse move"); // fork: backstop, see rehideCursorIfShown
    }
    break;
  case kCGEventScrollWheel:
    computer->onScrollEvent(event);
    break;
  case kCGEventKeyDown:
  case kCGEventKeyUp:
  case kCGEventFlagsChanged:
    computer->onKey(event);
    break;
  case kCGEventTapDisabledByTimeout:
    // Re-enable our event-tap if we still have accessibility permissions
    if (computer->checkAXPermissions()) {
      CGEventTapEnable(computer->m_eventTapPort, true);
      LOG_INFO("quartz event tap was disabled by timeout, re-enabling");
    }
    break;
  case kCGEventTapDisabledByUserInput:
    LOG_ERR("quartz event tap was disabled by user input");
    break;
  case NX_NULLEVENT:
    break;
  default:
    if (type == NX_SYSDEFINED) {
      if (isMediaKeyEvent(event)) {
        LOG_VERBOSE("detected media key event");
        computer->onMediaKey(event);
      } else {
        LOG_VERBOSE("ignoring unknown system defined event");
        return event;
      }
      break;
    }

    LOG_VERBOSE("unknown quartz event type: 0x%02x", type);
  }

  if (computer->m_isOnComputer) {
    return event;
  } else {
    return nullptr;
  }
}

CGEventRef OSXComputer::handleCGSessionEvent(CGEventTapProxy, CGEventType type, CGEventRef event, void *refcon)
{
  // fork. Input from the hardware reaches this tap only while the cursor is
  // on this computer: off-computer handleCGInputEvent consumes it at the HID
  // level. So off-computer everything seen here was posted by a program
  // (Logi Options+ posts the shortcuts it maps mouse buttons to at the
  // session level). Forward it to the client and keep it from macOS.
  auto *computer = static_cast<OSXComputer *>(refcon);
  if (type == kCGEventTapDisabledByTimeout || type == kCGEventTapDisabledByUserInput) {
    if (computer->m_sessionTapPort) {
      CGEventTapEnable(computer->m_sessionTapPort, true);
      LOG_INFO("session event tap was disabled, re-enabling");
    }
    return event;
  }
  if (computer->m_isOnComputer || !computer->m_isPrimary) {
    return event;
  }
  static const int64_t s_ownPid = getpid();
  if (CGEventGetIntegerValueField(event, kCGEventSourceUnixProcessID) == s_ownPid) {
    return event;
  }
  switch (type) {
  case kCGEventKeyDown:
  case kCGEventKeyUp: {
    const int64_t keycode = CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode);
    if (keycode == kVK_F14 || keycode == kVK_F15) {
      computer->sendBrightnessKey(keycode == kVK_F15, type == kCGEventKeyDown);
      if (type == kCGEventKeyDown) {
        LOG_INFO(
            "diag: posted F%d (macOS brightness %s) from pid %lld went to the client as brightness %s",
            keycode == kVK_F15 ? 15 : 14, keycode == kVK_F15 ? "up" : "down",
            (long long)CGEventGetIntegerValueField(event, kCGEventSourceUnixProcessID), keycode == kVK_F15 ? "up" : "down"
        );
      }
      return nullptr;
    }
    computer->onSyntheticKey(event);
    break;
  }
  case kCGEventFlagsChanged:
    computer->onKey(event);
    break;
  case kCGEventLeftMouseDown:
  case kCGEventRightMouseDown:
  case kCGEventOtherMouseDown:
    computer->onMouseButton(true, CGEventGetIntegerValueField(event, kCGMouseEventButtonNumber) + 1);
    break;
  case kCGEventLeftMouseUp:
  case kCGEventRightMouseUp:
  case kCGEventOtherMouseUp:
    computer->onMouseButton(false, CGEventGetIntegerValueField(event, kCGMouseEventButtonNumber) + 1);
    break;
  case kCGEventScrollWheel:
    computer->onScrollEvent(event);
    break;
  default:
    if (type == NX_SYSDEFINED && isMediaKeyEvent(event)) {
      computer->onMediaKey(event); // brightness and volume
    }
    break;
  }
  if ((type == kCGEventKeyDown && isShortcutLike(event)) || type == kCGEventOtherMouseDown || type == NX_SYSDEFINED) {
    LOG_INFO(
        "diag: posted input (type %d, key %lld, flags 0x%llx) from pid %lld went to the client", (int)type,
        (long long)CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode),
        (unsigned long long)CGEventGetFlags(event),
        (long long)CGEventGetIntegerValueField(event, kCGEventSourceUnixProcessID)
    );
  }
  return nullptr;
}

namespace {
// fork: Logi Options+ posts its button shortcuts from logioptionsplus_agent
bool isOptionsPlus(int64_t pid)
{
  char name[2 * MAXCOMLEN + 1] = {};
  if (pid <= 0 || proc_name(static_cast<int>(pid), name, sizeof(name)) <= 0)
    return false;
  return std::strncmp(name, "logioptionsplus", 15) == 0;
}
} // namespace

void OSXComputer::onSyntheticKey(CGEventRef event)
{
  // fork: a key posted by a program while the cursor is on the client. Its
  // modifiers come one of two ways: as flags on the key event (posted at the
  // session level), or set in the HID system state beforehand with no
  // modifier key events (Logi Options+ at the HID level: the arrow it posts
  // for Control+Up carries no flags). Either way the client never saw those
  // modifiers go down, so press the union for the key and restore the
  // client's previous modifiers once it goes up.
  static const CGEventFlags s_mods =
      kCGEventFlagMaskShift | kCGEventFlagMaskControl | kCGEventFlagMaskAlternate | kCGEventFlagMaskCommand;
  const CGEventFlags eventFlags = CGEventGetFlags(event);
  const CGEventFlags hidFlags = CGEventSourceFlagsState(kCGEventSourceStateHIDSystemState);
  CGEventFlags flags = (eventFlags | hidFlags) & s_mods;
  const bool down = CGEventGetType(event) == kCGEventKeyDown;
  const auto keycode = CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode);

  // A plain F11 posted by a program is macOS's Show Desktop shortcut (Logi
  // Options+ gesture button click, set to the F11 keystroke because its own
  // Show Desktop action messages the Dock directly and cannot be caught).
  // On the client F11 means full screen, so send Control+F11 instead, which
  // homelab-intel-mbp binds to show desktop there. F11 typed on a keyboard
  // has no source pid and never comes here.
  if (keycode == kVK_F11 && flags == 0) {
    flags = kCGEventFlagMaskControl;
    if (down) {
      LOG_INFO("diag: posted F11 (macOS Show Desktop) went to the client as Control+F11");
    }
  }

  // Command+Left/Right from Logi Options+ (its back/forward buttons) -> mouse
  // buttons 4/5, which mean back/forward on Linux (see OSXSyntheticButton.h).
  // The press sends the whole click; the key's auto-repeats and its release
  // are swallowed whatever flags they carry.
  using deskflow::osx::SyntheticKeyAction;
  const bool repeat = CGEventGetIntegerValueField(event, kCGKeyboardEventAutorepeat) != 0;
  const int64_t pid = CGEventGetIntegerValueField(event, kCGEventSourceUnixProcessID);
  const bool arrow = keycode == deskflow::osx::kSyntheticLeftArrow || keycode == deskflow::osx::kSyntheticRightArrow;
  uint16_t asButton = 0;
  if (arrow && down && !repeat) {
    asButton = deskflow::osx::syntheticKeyButton(flags, keycode, isOptionsPlus(pid));
  }
  const SyntheticKeyAction action = m_syntheticAsButton.onKey(down, repeat, keycode, asButton);
  if (arrow && pid > 0) {
    LOG_INFO(
        "diag: posted %s arrow %s%s (key %lld, flags 0x%llx, HID state 0x%llx) from pid %lld: %s",
        keycode == deskflow::osx::kSyntheticLeftArrow ? "left" : "right", down ? "down" : "up", repeat ? " (repeat)" : "",
        (long long)keycode, (unsigned long long)eventFlags, (unsigned long long)hidFlags, (long long)pid,
        action == SyntheticKeyAction::Click     ? (asButton == 4 ? "click of button 4 (back)" : "click of button 5 (forward)")
        : action == SyntheticKeyAction::Swallow ? "swallowed (sent as a click on its press)"
                                                : "sent as a key"
    );
  }
  if (action == SyntheticKeyAction::Click) {
    onMouseButton(true, asButton);
    onMouseButton(false, asButton);
    return;
  }
  if (action == SyntheticKeyAction::Swallow) {
    return;
  }

  if (down) {
    const KeyModifierMask before = getActiveModifiers();
    const KeyModifierMask wanted = m_keyState->mapModifiersFromOSX(flags);
    if (wanted != before) {
      m_keyState->handleModifierKeys(getEventTarget(), before, wanted);
      m_syntheticRestore = before;
      m_hasSyntheticRestore = true;
    }
    onKey(event);
  } else {
    onKey(event);
    if (m_hasSyntheticRestore) {
      m_keyState->handleModifierKeys(getEventTarget(), getActiveModifiers(), m_syntheticRestore);
      m_hasSyntheticRestore = false;
    }
  }
}

void OSXComputer::MouseButtonState::set(uint32_t button, EMouseButtonState state)
{
  bool newState = (state == kMouseButtonDown);
  m_buttons.set(button, newState);
}

bool OSXComputer::MouseButtonState::any()
{
  return m_buttons.any();
}

void OSXComputer::MouseButtonState::reset()
{
  m_buttons.reset();
}

void OSXComputer::MouseButtonState::overwrite(uint32_t buttons)
{
  m_buttons = std::bitset<NumButtonIDs>(buttons);
}

bool OSXComputer::MouseButtonState::test(uint32_t button) const
{
  return m_buttons.test(button);
}

int8_t OSXComputer::MouseButtonState::getFirstButtonDown() const
{
  if (m_buttons.any()) {
    for (unsigned short button = 0; button < m_buttons.size(); button++) {
      if (m_buttons.test(button)) {
        return button;
      }
    }
  }
  return -1;
}

char *OSXComputer::CFStringRefToUTF8String(CFStringRef aString)
{
  if (aString == nullptr) {
    return nullptr;
  }

  CFIndex length = CFStringGetLength(aString);
  CFIndex maxSize = CFStringGetMaximumSizeForEncoding(length, kCFStringEncodingUTF8);
  char *buffer = (char *)malloc(maxSize);

  if (!CFStringGetCString(aString, buffer, maxSize, kCFStringEncodingUTF8)) {
    free(buffer);
    buffer = nullptr;
  }

  return buffer;
}

void OSXComputer::waitForCarbonLoop() const
{
  if (*m_carbonLoopReady) {
    LOG_DEBUG("carbon loop already ready");
    return;
  }

  Lock lock(m_carbonLoopMutex);

  LOG_DEBUG("waiting for carbon loop");

  double timeout = Arch::time() + kCarbonLoopWaitTimeout;
  while (!m_carbonLoopReady->wait()) {
    if (Arch::time() > timeout) {
      LOG_DEBUG("carbon loop not ready, waiting again");
      timeout = Arch::time() + kCarbonLoopWaitTimeout;
    }
  }

  LOG_DEBUG("carbon loop ready");
}

std::string OSXComputer::getSecureInputApp() const
{
  if (IsSecureEventInputEnabled()) {
    int secureInputProcessPID = getSecureInputEventPID();
    if (secureInputProcessPID == 0)
      return "unknown";
    return getProcessName(secureInputProcessPID);
  }
  return "";
}

int getSecureInputEventPID()
{
  io_service_t service = MACH_PORT_NULL, service_root = MACH_PORT_NULL;
  mach_port_t masterPort;

  kern_return_t kr = IOMasterPort(MACH_PORT_NULL, &masterPort);
  if (kr != KERN_SUCCESS)
    return 0;

  // IO registry refuses to tap into the root level directly
  // as a workaround access the parent of the top user level
  service = IORegistryEntryFromPath(masterPort, kIOServicePlane ":/");
  IORegistryEntryGetParentEntry(service, kIOServicePlane, &service_root);

  std::unique_ptr<std::remove_pointer<CFTypeRef>::type, decltype(&CFRelease)> consoleUsers(
      IORegistryEntrySearchCFProperty(
          service_root, kIOServicePlane, CFSTR("IOConsoleUsers"), nullptr,
          kIORegistryIterateParents | kIORegistryIterateRecursively
      ),
      CFRelease
  );
  if (!consoleUsers)
    return 0;

  CFTypeID type = CFGetTypeID(consoleUsers.get());
  if (type != CFArrayGetTypeID())
    return 0;

  CFTypeRef dict = CFArrayGetValueAtIndex((CFArrayRef)consoleUsers.get(), 0);
  if (!dict)
    return 0;

  type = CFGetTypeID(dict);
  if (type != CFDictionaryGetTypeID())
    return 0;

  CFTypeRef secureInputPID = nullptr;
  CFDictionaryGetValueIfPresent((CFDictionaryRef)dict, CFSTR("kCGSSessionSecureInputPID"), &secureInputPID);

  if (secureInputPID == nullptr)
    return 0;

  type = CFGetTypeID(secureInputPID);
  if (type != CFNumberGetTypeID())
    return 0;

  auto pidRef = (CFNumberRef)secureInputPID;
  CFNumberType numberType = CFNumberGetType(pidRef);
  if (numberType != kCFNumberSInt32Type)
    return 0;

  int pid;
  CFNumberGetValue(pidRef, kCFNumberSInt32Type, &pid);
  return pid;
}

std::string getProcessName(int pid)
{
  if (!pid)
    return "";
  char buf[128];
  proc_name(pid, buf, sizeof(buf));
  return buf;
}

#pragma GCC diagnostic ignored "-Wdeprecated-declarations"

void setZeroSuppressionInterval()
{
  CGSetLocalEventsSuppressionInterval(0.0);
}

void avoidSupression()
{
  // avoid suppression of local hardware events
  // stkamp@users.sourceforge.net
  CGSetLocalEventsFilterDuringSupressionState(
      kCGEventFilterMaskPermitAllEvents, kCGEventSupressionStateSupressionInterval
  );
  CGSetLocalEventsFilterDuringSupressionState(
      (kCGEventFilterMaskPermitLocalKeyboardEvents | kCGEventFilterMaskPermitSystemDefinedEvents),
      kCGEventSupressionStateRemoteMouseDrag
  );
}

// fork: diagnostics for "both computers show a cursor" (2026-12-11). While the
// cursor is on a client this computer's cursor should stay hidden; another app
// can make it show again. Checked on every local mouse move while off this
// computer (the event that would reveal it), logged only when it changes, with
// the app in front.
std::string frontAppName()
{
  NSRunningApplication *front = [[NSWorkspace sharedWorkspace] frontmostApplication];
  if (!front) {
    return "?";
  }
  return std::string(front.localizedName ? front.localizedName.UTF8String : "?") + " (pid " +
         std::to_string(front.processIdentifier) + ")";
}

void logCursorVisibility()
{
  // CGCursorIsVisible is probably deprecated because its unreliable.
  if (!CGCursorIsVisible()) {
    LOG_WARN("cursor may not be visible");
  }
}

void avoidHesitatingCursor()
{
  // This used to be necessary to get smooth mouse motion on other computers,
  // but now is just to avoid a hesitating cursor when transitioning to
  // the primary (this) computer.
  CGSetLocalEventsSuppressionInterval(0.0001);
}

#pragma GCC diagnostic error "-Wdeprecated-declarations"
