/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-FileCopyrightText: (C) 2025 Alex Rodionov (Maccy)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

// The window is a port of Maccy's FloatingPanel and its cursor position:
// Maccy/FloatingPanel.swift, Maccy/PopupPosition.swift and the metrics in
// Maccy/Observables/Popup.swift, Maccy/Views/ContentView.swift and
// Maccy/Views/VisualEffectView.swift of https://github.com/p0deje/Maccy at
// commit 4f63376667ef8f104f3e211d615551b1983df0ef, under this licence:
//
// The MIT License (MIT)
//
// Copyright (c) 2025 Alex Rodionov
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
// THE SOFTWARE.

#include "PopupWindow.h"

#include <QCoreApplication>
#include <QEvent>
#include <QWidget>
#include <QWindow>
#include <QtGlobal>

#import <AppKit/AppKit.h>

#include <algorithm>

namespace {

// Popup.swift: the padding the list is inset by; the corner radius of the
// rows (the window's is that plus the padding)
constexpr CGFloat kHorizontalPadding = 5;

bool atLeastMacOS26()
{
  if (@available(macOS 26.0, *))
    return true;
  return false;
}

} // namespace

// FloatingPanel.swift
@interface DeskflowFloatingPanel : NSPanel
@property(nonatomic) BOOL isPresented;
@property(nonatomic) BOOL heldOpen;
@property(nonatomic, copy) void (^onClose)(void);
@end

@implementation DeskflowFloatingPanel

- (instancetype)initWithContentRect:(NSRect)contentRect
{
  self = [super initWithContentRect:contentRect
                          styleMask:NSWindowStyleMaskNonactivatingPanel | NSWindowStyleMaskResizable |
                                    NSWindowStyleMaskClosable | NSWindowStyleMaskFullSizeContentView
                            backing:NSBackingStoreBuffered
                              defer:NO];
  if (self == nil)
    return nil;
  self.releasedWhenClosed = NO;
  self.animationBehavior = NSWindowAnimationBehaviorNone;
  self.floatingPanel = YES;
  self.level = NSStatusWindowLevel;
  self.collectionBehavior = NSWindowCollectionBehaviorAuxiliary | NSWindowCollectionBehaviorStationary |
                            NSWindowCollectionBehaviorMoveToActiveSpace |
                            NSWindowCollectionBehaviorFullScreenAuxiliary;
  self.titleVisibility = NSWindowTitleHidden;
  self.titlebarAppearsTransparent = YES;
  self.movableByWindowBackground = YES;
  self.hidesOnDeactivate = NO;
  self.backgroundColor = NSColor.clearColor;
  self.titlebarSeparatorStyle = NSTitlebarSeparatorStyleNone;
  [self standardWindowButton:NSWindowCloseButton].hidden = YES;
  [self standardWindowButton:NSWindowMiniaturizeButton].hidden = YES;
  [self standardWindowButton:NSWindowZoomButton].hidden = YES;
  return self;
}

// Close automatically when out of focus, e.g. outside click
- (void)resignKeyWindow
{
  [super resignKeyWindow];
  // not while a dialog of the popup is open
  if (!self.heldOpen)
    [self close];
}

- (void)close
{
  [super close];
  if (!self.isPresented)
    return;
  self.isPresented = NO;
  if (self.onClose != nil)
    self.onClose();
}

// Allow text inputs inside the panel to receive focus
- (BOOL)canBecomeKeyWindow
{
  return YES;
}

@end

namespace deskflow::gui::clipboard::popup {

namespace {

DeskflowFloatingPanel *s_panel = nil;
NSView *s_container = nil; // the view the Qt widgets are embedded in

// Qt's Cocoa view sends key events to its "top-level" window (QNSView handleKeyEvent:
// [self topLevelWindow], which walks up from a QWidgetWindow through every parent), and that is
// the foreign window of the panel's container here, which has no widgets: Esc, the arrows, Return
// and the shortcuts were lost (typed text goes another way, to the focus object). Hand them on.
class KeyForwarder : public QObject
{
public:
  KeyForwarder(QWidget *popup, QObject *parent) : QObject(parent), m_popup(popup)
  {
  }

protected:
  bool eventFilter(QObject *watched, QEvent *event) override
  {
    switch (event->type()) {
    case QEvent::KeyPress:
    case QEvent::KeyRelease:
    case QEvent::ShortcutOverride: {
      QWidget *target = m_popup->focusWidget() != nullptr ? m_popup->focusWidget() : m_popup;
      QCoreApplication::sendEvent(target, event);
      return true;
    }
    default:
      return QObject::eventFilter(watched, event);
    }
  }

private:
  QWidget *m_popup;
};

NSView *qtView(QWidget *popup)
{
  return reinterpret_cast<NSView *>(popup->winId());
}

// PopupPosition.swift, .cursor: the top-left corner at the pointer,
// constrained to the visible frame of the screen the pointer is on
NSPoint originAtCursor(NSSize size)
{
  const NSPoint mouse = NSEvent.mouseLocation;
  NSPoint origin = NSMakePoint(mouse.x, mouse.y - size.height);
  NSScreen *screen = nil;
  for (NSScreen *s in NSScreen.screens) {
    if (NSMouseInRect(mouse, s.frame, NO)) {
      screen = s;
      break;
    }
  }
  if (screen == nil)
    return origin;
  const NSRect frame = screen.visibleFrame;
  origin.x = std::min(std::max(origin.x, NSMinX(frame)), NSMaxX(frame) - size.width);
  origin.y = std::min(std::max(origin.y, NSMinY(frame)), NSMaxY(frame) - size.height);
  return origin;
}

// PopupPosition.swift, .statusItem: the top-left corner under the menu-bar icon's
// bottom-left corner, constrained to that screen (anchor in Qt's global coordinates)
NSPoint originUnder(const QRect &anchor, NSSize size)
{
  const CGFloat primaryTop = NSMaxY(NSScreen.screens.firstObject.frame);
  const NSPoint corner = NSMakePoint(anchor.x(), primaryTop - (anchor.y() + anchor.height()));
  NSPoint origin = NSMakePoint(corner.x, corner.y - size.height);
  const NSPoint centre = NSMakePoint(anchor.center().x(), primaryTop - anchor.center().y());
  NSScreen *screen = NSScreen.mainScreen;
  for (NSScreen *s in NSScreen.screens) {
    if (NSMouseInRect(centre, s.frame, NO)) {
      screen = s;
      break;
    }
  }
  if (screen != nil) {
    const NSRect frame = screen.visibleFrame;
    origin.x = std::min(std::max(origin.x, NSMinX(frame)), NSMaxX(frame) - size.width);
    origin.y = std::min(std::max(origin.y, NSMinY(frame)), NSMaxY(frame) - size.height);
  }
  return origin;
}

// the panel's size is the popup widget's
void sizePanelToWidget(QWidget *popup, bool keepTop)
{
  NSRect frame = s_panel.frame;
  const CGFloat top = NSMaxY(frame);
  frame.size = NSMakeSize(popup->width(), popup->height());
  if (keepTop)
    frame.origin.y = top - frame.size.height;
  // keep it inside the screen it is on (FloatingPanel's verticallyResize does
  // not need to: its height never exceeds the remembered size)
  if (NSScreen *screen = s_panel.screen; screen != nil) {
    const NSRect area = screen.visibleFrame;
    frame.origin.x = std::min(std::max(frame.origin.x, NSMinX(area)), NSMaxX(area) - frame.size.width);
    frame.origin.y = std::min(std::max(frame.origin.y, NSMinY(area)), NSMaxY(area) - frame.size.height);
  }
  [s_panel setFrame:frame display:YES];
}

} // namespace

Qt::WindowFlags flags()
{
  return Qt::Window | Qt::FramelessWindowHint;
}

void prepare(QWidget *popup, std::function<void()> closed)
{
  // the widgets draw on the panel's glass or vibrancy
  popup->setAttribute(Qt::WA_TranslucentBackground, true);
  popup->setAttribute(Qt::WA_NativeWindow, true);

  const NSRect rect = NSMakeRect(0, 0, popup->width(), popup->height());
  s_panel = [[DeskflowFloatingPanel alloc] initWithContentRect:rect];
  s_panel.onClose = ^{
    if (closed)
      closed();
  };

  // ContentView.swift: glass from macOS 26, popover vibrancy before
  NSView *background = nil;
  if (@available(macOS 26.0, *)) {
    NSGlassEffectView *glass = [[NSGlassEffectView alloc] initWithFrame:rect];
    glass.style = NSGlassEffectViewStyleRegular;
    s_container = [[NSView alloc] initWithFrame:rect];
    glass.contentView = s_container;
    background = glass;
  } else {
    NSVisualEffectView *effect = [[NSVisualEffectView alloc] initWithFrame:rect];
    effect.material = NSVisualEffectMaterialPopover;
    effect.blendingMode = NSVisualEffectBlendingModeBehindWindow;
    effect.state = NSVisualEffectStateActive;
    s_container = effect;
    background = effect;
  }
  s_panel.contentView = background;

  // FloatingPanel.applyRoundedCorners
  const CGFloat radius = cornerRadius() + kHorizontalPadding;
  for (NSView *view in @[ background, background.superview ?: background ]) {
    view.wantsLayer = YES;
    view.layer.cornerRadius = radius;
    view.layer.cornerCurve = kCACornerCurveContinuous;
    view.layer.masksToBounds = YES;
  }

  // the Qt widgets go inside
  QWindow *container = QWindow::fromWinId(reinterpret_cast<WId>(s_container));
  container->installEventFilter(new KeyForwarder(popup, container));
  popup->winId();
  popup->windowHandle()->setParent(container);
  popup->move(0, 0);
  qtView(popup).autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
}

void show(QWidget *popup, const QRect &anchor)
{
  // FloatingPanel.open
  [s_panel setContentSize:NSMakeSize(popup->width(), popup->height())];
  const NSSize size = s_panel.frame.size;
  [s_panel setFrameOrigin:anchor.isValid() ? originUnder(anchor, size) : originAtCursor(size)];
  popup->move(0, 0);
  popup->show();
  [s_panel orderFrontRegardless];
  [s_panel makeKeyWindow];
  [s_panel makeFirstResponder:qtView(popup)];
  s_panel.isPresented = YES;
}

void hide(QWidget *popup)
{
  if (s_panel.isPresented) {
    s_panel.isPresented = NO; // closed on purpose: no callback
    [s_panel close];
  }
  popup->hide();
}

void fitToContent(QWidget *popup)
{
  if (s_panel.isPresented)
    sizePanelToWidget(popup, true);
}

void holdOpen(bool held)
{
  s_panel.heldOpen = held;
  if (held)
    [NSApp activateIgnoringOtherApps:YES]; // a dialog is a window of its own
  else if (s_panel.isPresented)
    [s_panel makeKeyAndOrderFront:nil];
}

bool hasNativeBackground()
{
  return true;
}

// Popup.swift
int rowHeight()
{
  return atLeastMacOS26() ? 24 : 22;
}

int cornerRadius()
{
  return atLeastMacOS26() ? 7 : 4;
}

} // namespace deskflow::gui::clipboard::popup
