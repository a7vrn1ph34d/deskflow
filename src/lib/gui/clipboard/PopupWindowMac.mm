/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "PopupWindow.h"

#include <QWidget>
#include <QtGlobal>

#import <AppKit/AppKit.h>

#include <algorithm>

namespace deskflow::gui::clipboard::popup {

namespace {

NSWindow *nativeWindow(QWidget *popup)
{
  auto *view = reinterpret_cast<NSView *>(popup->winId());
  return view != nil ? view.window : nil;
}

// the screen the point is on (Cocoa coordinates: origin bottom-left)
NSScreen *screenAt(NSPoint point)
{
  for (NSScreen *screen in NSScreen.screens) {
    if (NSPointInRect(point, screen.frame))
      return screen;
  }
  return NSScreen.mainScreen;
}

} // namespace

Qt::WindowFlags flags()
{
  // Qt makes a Qt::Tool window an NSPanel, the only kind that can be key
  // without its app being active
  return Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint;
}

void prepare(QWidget *popup)
{
  // a tool window is hidden when its app is not active: this one never is
  popup->setAttribute(Qt::WA_MacAlwaysShowToolWindow, true);
  // Qt's show() must not activate the app; show() below makes it key itself
  popup->setAttribute(Qt::WA_ShowWithoutActivating, true);
  NSWindow *window = nativeWindow(popup);
  if (![window isKindOfClass:NSPanel.class]) {
    qWarning("clipboard history: the popup is not a panel (%s); it will activate Deskflow", window.className.UTF8String);
    return;
  }
  auto *panel = static_cast<NSPanel *>(window);
  panel.styleMask |= NSWindowStyleMaskNonactivatingPanel;
  panel.becomesKeyOnlyIfNeeded = NO;
  panel.floatingPanel = YES;
  panel.hidesOnDeactivate = NO;
}

void show(QWidget *popup)
{
  popup->show();
  NSWindow *window = nativeWindow(popup);
  if (![window isKindOfClass:NSPanel.class]) {
    popup->raise();
    popup->activateWindow();
    return;
  }
  // over other apps' windows and full-screen apps, on the space in use
  window.level = NSPopUpMenuWindowLevel;
  window.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary |
                              NSWindowCollectionBehaviorTransient;
  [window makeKeyAndOrderFront:nil];
}

void place(QWidget *popup, bool atPointer)
{
  NSWindow *window = nativeWindow(popup);
  if (window == nil)
    return;
  // the frame Qt is about to show (the native frame can be stale before show)
  NSRect frame = window.frame;
  frame.size = NSMakeSize(popup->width(), popup->height());
  const NSPoint pointer = NSEvent.mouseLocation;
  NSScreen *screen = screenAt(atPointer ? pointer : NSMakePoint(NSMidX(window.frame), NSMidY(window.frame)));
  const NSRect area = screen.visibleFrame; // without the menu bar and the Dock
  if (atPointer) {
    // top-left corner at the pointer
    frame.origin = NSMakePoint(pointer.x, pointer.y - frame.size.height);
  } else {
    // grow downwards: the top edge stays
    frame.origin.y = NSMaxY(window.frame) - frame.size.height;
  }
  frame.origin.x = std::min(frame.origin.x, NSMaxX(area) - frame.size.width);
  frame.origin.x = std::max(frame.origin.x, NSMinX(area));
  frame.origin.y = std::max(frame.origin.y, NSMinY(area));
  frame.origin.y = std::min(frame.origin.y, NSMaxY(area) - frame.size.height);
  // back to Qt's coordinates (origin top-left of the primary screen)
  const CGFloat primaryTop = NSMaxY(NSScreen.screens.firstObject.frame);
  popup->move(qRound(frame.origin.x), qRound(primaryTop - NSMaxY(frame)));
}

void activateApp()
{
  [NSApp activateIgnoringOtherApps:YES];
}

} // namespace deskflow::gui::clipboard::popup
