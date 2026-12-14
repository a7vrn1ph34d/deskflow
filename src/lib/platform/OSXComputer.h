/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025 Deskflow Developers
 * SPDX-FileCopyrightText: (C) 2012 - 2016 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2004 Chris Schoeneman
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <chrono>
#include <functional>
#include <mutex>
#include <string>

#include "deskflow/PlatformComputer.h"
#include "platform/OSXClipboard.h"
#include "platform/OSXPowerManager.h"
#include "platform/OSXSyntheticButton.h"

#include <Carbon/Carbon.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <mach/mach_init.h>
#include <mach/mach_interface.h>
#include <mach/mach_port.h>

#include <array>
#include <bitset>
#include <map>
#include <memory>
#include <thread>
#include <vector>

extern "C"
{
  using CGSConnectionID = int;
  CGError CGSSetConnectionProperty(CGSConnectionID cid, CGSConnectionID targetCID, CFStringRef key, CFTypeRef value);
  int _CGSDefaultConnection();
}

template <class T> class CondVar;
class EventQueueTimer;
class Mutex;
class Thread;
class OSXKeyState;
class OSXScreenSaver;
class IEventQueue;
class Mutex;

//! Implementation of IPlatformComputer for OS X
class OSXComputer : public PlatformComputer
{
public:
  OSXComputer(IEventQueue *events, bool isPrimary, bool enableLangSync = false);

  virtual ~OSXComputer();

  IEventQueue *getEvents() const
  {
    return m_events;
  }

  // IComputer overrides
  void *getEventTarget() const override;
  bool getClipboard(ClipboardID id, IClipboard *) const override;
  void getShape(int32_t &x, int32_t &y, int32_t &width, int32_t &height) const override;
  void getCursorPos(int32_t &x, int32_t &y) const override;

  // IPrimaryComputer overrides
  void reconfigure(uint32_t activeSides) override;
  uint32_t activeSides() override;
  void warpCursor(int32_t x, int32_t y) override;
  uint32_t registerHotKey(KeyID key, KeyModifierMask mask) override;
  void unregisterHotKey(uint32_t id) override;
  void fakeInputBegin() override;
  void fakeInputEnd() override;
  int32_t getJumpZoneSize() const override;
  bool isAnyMouseButtonDown(uint32_t &buttonID) const override;
  void getCursorCenter(int32_t &x, int32_t &y) const override;

  // ISecondaryComputer overrides
  void fakeMouseButton(ButtonID id, bool press) override;
  void fakeMouseMove(int32_t x, int32_t y) override;
  void fakeMouseRelativeMove(int32_t dx, int32_t dy) const override;
  void fakeMouseWheel(ScrollDelta delta) const override;

  // IPlatformComputer overrides
  void enable() override;
  void disable() override;
  void enter() override;
  bool canLeave() override;
  void leave() override;
  bool setClipboard(ClipboardID, const IClipboard *) override;
  bool supportsClipboardItems() const override
  {
    return true; // fork (clipboard v2): OSXPasteboardSync
  }
  void setClipboardItem(ClipboardItemPtr item) override;
  void checkClipboards() override;
  void openScreensaver(bool notify) override;
  void closeScreensaver() override;
  void screensaver(bool activate) override;
  void resetOptions() override;
  void setOptions(const OptionsList &options) override;
  void setSequenceNumber(uint32_t) override;
  bool isPrimary() const override;
  std::string getSecureInputApp() const override;

  void waitForCarbonLoop() const;

protected:
  // IPlatformComputer overrides
  void handleSystemEvent(const Event &e) override;
  void updateButtons() override;
  IKeyState *getKeyState() const override;

private:
  bool updateComputerShape();
  bool updateComputerShape(const CGDirectDisplayID, const CGDisplayChangeSummaryFlags);
  void postMouseEvent(CGPoint &) const;

  // convenience function to send events
  void sendEvent(EventTypes type, void * = nullptr) const;
  void sendClipboardEvent(EventTypes type, ClipboardID id) const;

  // message handlers
  bool onMouseMove(CGEventRef event);
  // mouse button handler.  pressed is true if this is a mousedown
  // event, false if it is a mouseup event.  macButton is the index
  // of the button pressed using the mac button mapping.
  bool onMouseButton(bool pressed, uint16_t macButton);
  bool onMouseWheel(int32_t xDelta, int32_t yDelta) const;
  // fork: continuous (trackpad) scroll in v120 units, see the .mm
  bool onScrollEvent(CGEventRef event);
  // fork: trackpad touches -> kMsgDTouchFrame (see deskflow/TouchFrame.h)
  void startTouchCapture();
  void stopTouchCapture();
  void sendTouchFrame(bool atStart) const;
  void resetTouches();

public:
  //! fork: one MultitouchSupport contact frame (called on its thread).
  //! Positions normalized, origin bottom-left; size in 1/100 mm.
  void onTouchContacts(
      int count, const int32_t *ids, const bool *touching, const float *xs, const float *ys, int widthMm100,
      int heightMm100
  );

private:

  void constructMouseButtonEventMap();

  bool onKey(CGEventRef event);

  void onMediaKey(CGEventRef event);

  bool onHotKey(EventRef event) const;

  // Added here to allow the carbon cursor hack to be called.
  void showCursor();
  void hideCursor();
  void diagCursorOffComputer();
  void diagCursorOnEnter();
  // fork (2026-12-11): macOS shows a cursor hidden by a background process
  // whenever another app comes to the front (research/cursor-probe run 2), so
  // while on a client the server hides it again each time that happens.
  void rehideCursorIfShown(const char *trigger);
  void checkCursorAfterActivation(const std::string &app);
  void ensureCursorShownAfterEnter();

  // map deskflow mouse button to mac buttons
  ButtonID mapDeskflowButtonToMac(uint16_t) const;

  // map mac mouse button to deskflow buttons
  ButtonID mapMacButtonToDeskflow(uint16_t) const;

  // map mac scroll wheel value to a deskflow scroll wheel value
  int32_t mapScrollWheelToDeskflow(int32_t) const;

  // get the current scroll wheel speed
  double getScrollSpeed() const;

  // Resolution switch callback
  static void displayReconfigurationCallback(CGDirectDisplayID, CGDisplayChangeSummaryFlags, void *);

  // fast user switch callback
  static pascal OSStatus userSwitchCallback(EventHandlerCallRef nextHandler, EventRef theEvent, void *inUserData);

  // sleep / wakeup support
  void watchSystemPowerThread(const void *);
  static void testCanceled(CFRunLoopTimerRef timer, void *info);
  static void powerChangeCallback(void *refcon, io_service_t service, natural_t messageType, void *messageArgument);
  void handlePowerChangeRequest(natural_t messageType, void *messageArgument);

  void handleConfirmSleep(const Event &event);

  bool checkAXPermissions();

  // global hotkey operating mode
  static bool isGlobalHotKeyOperatingModeAvailable();
  static void setGlobalHotKeysEnabled(bool enabled);
  static bool getGlobalHotKeysEnabled();

  // Quartz event tap support
  static CGEventRef handleCGInputEvent(CGEventTapProxy proxy, CGEventType type, CGEventRef event, void *refcon);
  // fork: second tap at the session level, after programs that post input
  // there (Logi Options+ turns mouse buttons into shortcuts this way). While
  // the cursor is on a client, such input goes to the client, not to macOS.
  static CGEventRef handleCGSessionEvent(CGEventTapProxy proxy, CGEventType type, CGEventRef event, void *refcon);
  void onSyntheticKey(CGEventRef event);
  // fork: a zoom gesture posted by a program (Logi Options+ "zoom" on a mouse
  // button) while on a client becomes a two-finger pinch on the client's touchpad
  void onPostedZoomGesture(CGEventRef event);
  // fork: F14/F15 are the brightness keys on macOS; posted by a program (Logi
  // Options+ "Brightness up/down") they reach the client as brightness keys
  void sendBrightnessKey(bool up, bool down) const;
  // fork: put the session tap ahead of other programs' session taps
  // (MonitorControl takes F14/F15 at the session level), on the tap thread
  void moveSessionTapToFront();
  void sendPinchFrame(bool fingersDown) const;
  bool m_pinchActive = false;
  double m_pinchScale = 1.0;
  // fork: client modifiers to restore after a posted key goes up (onSyntheticKey)
  KeyModifierMask m_syntheticRestore = 0;
  bool m_hasSyntheticRestore = false;
  // fork: posted keys that went to the client as a mouse click (onSyntheticKey)
  deskflow::osx::SyntheticButtonKeys m_syntheticAsButton;
  static CGEventRef
  handleCGInputEventSecondary(CGEventTapProxy proxy, CGEventType type, CGEventRef event, void *refcon);

  // convert CFString to char*
  static char *CFStringRefToUTF8String(CFStringRef aString);

private:
  struct HotKeyItem
  {
  public:
    HotKeyItem(uint32_t, uint32_t);
    HotKeyItem(EventHotKeyRef, uint32_t, uint32_t);

    EventHotKeyRef getRef() const;

    bool operator<(const HotKeyItem &) const;

  private:
    EventHotKeyRef m_ref;
    uint32_t m_keycode;
    uint32_t m_mask;
  };

  enum EMouseButtonState
  {
    kMouseButtonUp = 0,
    kMouseButtonDragged,
    kMouseButtonDown,
    kMouseButtonStateMax
  };

  class MouseButtonState
  {
  public:
    void set(uint32_t button, EMouseButtonState state);
    bool any();
    void reset();
    void overwrite(uint32_t buttons);

    bool test(uint32_t button) const;
    int8_t getFirstButtonDown() const;

  private:
    std::bitset<NumButtonIDs> m_buttons;
  };

  using HotKeyMap = std::map<uint32_t, HotKeyItem>;
  using HotKeyIDList = std::vector<uint32_t>;
  using ModifierHotKeyMap = std::map<KeyModifierMask, uint32_t>;
  using HotKeyToIDMap = std::map<HotKeyItem, uint32_t>;

  // true if screen is being used as a primary screen, false otherwise
  bool m_isPrimary;

  // true if mouse has entered the screen
  bool m_isOnComputer;

  // fork: sub-notch remainder of continuous scrolling (v120 units)
  double m_scrollRemX = 0.0;
  double m_scrollRemY = 0.0;

  // fork: trackpad touch forwarding state (slots 0..4), fed by
  // MultitouchSupport. Slots hold MT finger identifiers (-1 = free);
  // positions are normalized, origin top-left. Fingers go to the client only
  // once two or more of them have moved 2 mm, so taps (handled by macOS as
  // clicks) never turn into taps on the client's touchpad.
  std::array<int32_t, 5> m_touchFingerId{-1, -1, -1, -1, -1};
  const void *m_mtDevices = nullptr; // CFArrayRef from MTDeviceCreateList
  std::array<bool, 5> m_touchDown{};
  std::array<double, 5> m_touchX{};
  std::array<double, 5> m_touchY{};
  std::array<bool, 5> m_touchStartValid{};
  std::array<double, 5> m_touchStartX{};
  std::array<double, 5> m_touchStartY{};
  double m_touchWidthMm = 0.0;
  double m_touchHeightMm = 0.0;
  bool m_touchActive = false;

  // fork: macOS accessibility zoom gesture, recognised for the client
  // (kMsgDScreenZoom): three-finger double tap toggles zoom; double tap and
  // keep the fingers down, then drag up/down to zoom in/out. A touch session
  // runs from the first finger down to the last finger up.
  void trackZoomGesture(int fingerCount, double moved);
  void sendScreenZoom(uint8_t action, double ratio) const;
  bool m_zoomInSession = false;
  double m_zoomSessionStart = 0.0;
  int m_zoomSessionMaxFingers = 0;
  double m_zoomSessionMoved = 0.0;
  double m_zoomLastTapEnd = -1.0;
  bool m_zoomArmed = false;    // this session started right after a three-finger tap
  bool m_zoomDragging = false;
  double m_zoomStartY = -1.0;  // finger centroid (mm) once three fingers were down
  double m_zoomLastRatio = 1.0;

  // the display
  CGDirectDisplayID m_displayID;

  uint32_t m_activeSides = 0;
  // screen shape stuff
  int32_t m_x, m_y;
  int32_t m_w, m_h;
  int32_t m_xCenter, m_yCenter;

  // mouse state
  mutable int32_t m_xCursor, m_yCursor;
  mutable bool m_cursorPosValid;

  // mouse event number (needed for macOS 27)
  uint32_t m_mouseEventNumber = 0;

  /* FIXME: this data structure is explicitly marked mutable due
     to a need to track the state of buttons since the remote
     side only lets us know of change events, and because the
     fakeMouseButton button method is marked 'const'. This is
     Evil, and this should be moved to a place where it need not
     be mutable as soon as possible. */
  mutable MouseButtonState m_buttonState;
  using MouseButtonEventMapType = std::map<uint16_t, CGEventType>;
  std::vector<MouseButtonEventMapType> MouseButtonEventMap;

  bool m_cursorHidden;
  // fork: our CGDisplayHideCursor calls not yet answered by a show (leave()'s
  // hide plus every re-hide that took effect); see platform/CursorBalance.h
  std::mutex m_cursorMutex;
  int m_cursorHides = 0;
  int m_rehides = 0;                                    // re-hides since leave(), for the log
  std::chrono::steady_clock::time_point m_rehideFailed{}; // last re-hide that did not take
  int m_showBudget = 0; // shows still allowed after enter (never more shows than hides)
  // delayed cursor checks run on a dispatch queue; they skip once this is gone
  struct CursorAlive
  {
    std::mutex mutex;
    bool alive = true;
  };
  std::shared_ptr<CursorAlive> m_cursorAlive = std::make_shared<CursorAlive>();
  void afterDelay(int ms, std::function<void()> fn);
  // fork: cursor diagnostics while on a client (diagCursorOffComputer)
  CGPoint m_frozenPos{};
  std::chrono::steady_clock::time_point m_leaveTime{};
  std::chrono::steady_clock::time_point m_diagBadSince{};
  bool m_diagVisible = false;
  bool m_diagFollows = false;
  int m_diagBadMoves = 0;
  void *m_diagObservers = nullptr; // NSArray of NSWorkspace observers

  // keyboard stuff
  OSXKeyState *m_keyState;

  // clipboards
  OSXClipboard m_pasteboard;
  uint32_t m_sequenceNumber;

  // screen saver stuff
  OSXScreenSaver *m_screensaver;
  bool m_screensaverNotify;

  // clipboard stuff
  bool m_ownClipboard;
  EventQueueTimer *m_clipboardTimer;

  // fork (clipboard v2): pasteboard change counts seen / written by us, and the
  // serial queue that reads the pasteboard off the input thread
  long m_clipboardChangeCount = -1;
  long m_clipboardOwnWrite = -1;
  void *m_clipboardQueue = nullptr; // dispatch_queue_t
  void readClipboardItemAsync(long changeCount);

  EventQueueTimer *m_axTimer;

  // fork: this computer's light/dark appearance for the clients
  // (EventTypes::PrimaryComputerAppearance, primary only): sent once after
  // enable() and each time it changes, from Qt's style hints
  struct AppearanceWatch;
  void startAppearanceWatch();
  void stopAppearanceWatch();
  EventQueueTimer *m_appearanceTimer = nullptr;
  std::shared_ptr<AppearanceWatch> m_appearanceWatch;

  // window object that gets user input events when the server
  // has focus.
  WindowRef m_hiddenWindow;
  // window object that gets user input events when the server
  // does not have focus.
  WindowRef m_userInputWindow;

  // fast user switching
  EventHandlerRef m_switchEventHandlerRef;

  // sleep / wakeup
  Mutex *m_pmMutex;
  Thread *m_pmWatchThread;
  CondVar<bool> *m_pmThreadReady;
  CFRunLoopRef m_pmRunloop;
  io_connect_t m_pmRootPort;
  IOPMAssertionID m_userActivityAssertionID = kIOPMNullAssertionID;

  // hot key stuff
  HotKeyMap m_hotKeys;
  HotKeyIDList m_oldHotKeyIDs;
  ModifierHotKeyMap m_modifierHotKeys;
  uint32_t m_activeModifierHotKey;
  KeyModifierMask m_activeModifierHotKeyMask;
  HotKeyToIDMap m_hotKeyToIDMap;

  // global hotkey operating mode
  static bool s_testedForGHOM;
  static bool s_hasGHOM;

  // Quartz input event support
  CFMachPortRef m_eventTapPort;
  CFRunLoopSourceRef m_eventTapRLSR;
  CFMachPortRef m_sessionTapPort = nullptr;     // fork
  CFRunLoopSourceRef m_sessionTapRLSR = nullptr; // fork
  std::thread m_eventTapThread;
  CFRunLoopRef m_eventTapRunLoop = nullptr;

  // for double click coalescing.
  double m_lastClickTime;
  int m_clickState;
  int32_t m_lastSingleClickXCursor;
  int32_t m_lastSingleClickYCursor;

  IEventQueue *m_events;

  std::unique_ptr<Thread> m_getDropTargetThread;
  std::string m_dropTarget;

  Mutex *m_carbonLoopMutex;
  CondVar<bool> *m_carbonLoopReady;

  OSXPowerManager m_powerManager;

  class OSXComputerImpl *m_impl;
};
