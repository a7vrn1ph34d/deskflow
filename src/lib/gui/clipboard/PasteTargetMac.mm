/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "PasteTarget.h"

#import <AppKit/AppKit.h>
#import <Carbon/Carbon.h>
#import <CoreGraphics/CoreGraphics.h>

#include <unistd.h>

namespace deskflow::gui::clipboard::paste {

namespace {

pid_t s_previous = 0;

void postCommandV()
{
  CGEventSourceRef source = CGEventSourceCreate(kCGEventSourceStateCombinedSessionState);
  // keys typed while the paste is posted would mix into it
  CGEventSourceSetLocalEventsFilterDuringSuppressionState(
      source, kCGEventFilterMaskPermitLocalMouseEvents | kCGEventFilterMaskPermitSystemDefinedEvents,
      kCGEventSuppressionStateSuppressionInterval
  );
  CGEventRef down = CGEventCreateKeyboardEvent(source, kVK_ANSI_V, true);
  CGEventRef up = CGEventCreateKeyboardEvent(source, kVK_ANSI_V, false);
  CGEventSetFlags(down, kCGEventFlagMaskCommand);
  CGEventSetFlags(up, kCGEventFlagMaskCommand);
  CGEventPost(kCGSessionEventTap, down);
  CGEventPost(kCGSessionEventTap, up);
  CFRelease(down);
  CFRelease(up);
  if (source != nullptr)
    CFRelease(source);
}

} // namespace

bool postsKeysItself()
{
  return true;
}

void rememberFrontmost()
{
  NSRunningApplication *app = NSWorkspace.sharedWorkspace.frontmostApplication;
  s_previous = (app != nil && app.processIdentifier != getpid()) ? app.processIdentifier : 0;
}

void restoreFrontmost()
{
  if (s_previous == 0)
    return;
  NSRunningApplication *app = [NSRunningApplication runningApplicationWithProcessIdentifier:s_previous];
  [app activateWithOptions:0];
}

void pasteIntoFrontmost(std::function<void(bool)> done)
{
  const pid_t target = s_previous;
  NSRunningApplication *front = NSWorkspace.sharedWorkspace.frontmostApplication;
  if (target == 0 || (front != nil && front.processIdentifier == target)) {
    postCommandV();
    if (done)
      done(true);
    return;
  }

  // wait for the app to be activated (an event, not a guess at the time it takes)
  __block id observer = nil;
  __block bool finished = false;
  auto finish = [done](bool pasted) {
    if (done)
      done(pasted);
  };
  observer = [NSWorkspace.sharedWorkspace.notificationCenter
      addObserverForName:NSWorkspaceDidActivateApplicationNotification
                  object:nil
                   queue:NSOperationQueue.mainQueue
              usingBlock:^(NSNotification *note) {
                NSRunningApplication *app = note.userInfo[NSWorkspaceApplicationKey];
                if (finished || app.processIdentifier != target)
                  return;
                finished = true;
                [NSWorkspace.sharedWorkspace.notificationCenter removeObserver:observer];
                postCommandV();
                finish(true);
              }];
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC), dispatch_get_main_queue(), ^{
    if (finished)
      return;
    finished = true;
    [NSWorkspace.sharedWorkspace.notificationCenter removeObserver:observer];
    finish(false); // never came back to the front: no paste into whatever is there
  });
  restoreFrontmost();
}

} // namespace deskflow::gui::clipboard::paste
