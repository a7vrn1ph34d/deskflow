/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "platform/RemoteDesktop.h"

#include <atomic>
#include <cstdint>
#include <string>

#include <gio/gio.h>

class IEventQueue;
class Thread;

namespace deskflow {

class EiComputer;

/*!
fork: a remote desktop session straight from GNOME's compositor
(org.gnome.Mutter.RemoteDesktop on the session bus), the same interface
xdg-desktop-portal-gnome and gnome-remote-desktop use underneath. Unlike the
portal it never shows a permission dialog and keeps no restore token, so a
portal crash or a lost token can no longer leave the clipboard or the pointer
off until the user clicks through a dialog again.

Only processes on the user's session bus can call it (the same trust as any
program the user runs); sandboxed apps cannot, they go through the portal.

While the screen is locked, mutter refuses new sessions ("Session creation
inhibited") and closes the running one. The session is then created again when
org.gnome.ScreenSaver reports the lock is gone, not by retrying on a timer;
a slow timer is only the fallback if that signal never comes.

Everything D-Bus runs on a private GMainContext in its own thread, so a slow
clipboard transfer never delays forwarded keys and mouse.
*/
class MutterRemoteDesktop : public IRemoteDesktop
{
public:
  MutterRemoteDesktop(EiComputer *computer, IEventQueue *events);
  ~MutterRemoteDesktop() override;
  MutterRemoteDesktop(const MutterRemoteDesktop &) = delete;
  MutterRemoteDesktop &operator=(const MutterRemoteDesktop &) = delete;

  void claimClipboard() const override;

  //! True if mutter's remote desktop service is on the session bus (GNOME)
  static bool isAvailable();

private:
  void glibThread(const void *);
  void schedule(unsigned int delayMs);
  void connectSession();
  void closeSession(bool notify);
  void claimClipboardNow();
  void handleSessionSignal(const char *signal, GVariant *params);
  void handleScreenSaver(bool active);
  void handleSelectionOwnerChanged(GVariant *options);
  void handleSelectionTransfer(const char *mime, uint32_t serial);
  GVariant *callSession(const char *method, GVariant *params, GUnixFDList **outFds, GError **error) const;

  EiComputer *m_computer;
  IEventQueue *m_events;

  GMainContext *m_context = nullptr;
  GMainLoop *m_loop = nullptr;
  Thread *m_thread = nullptr;
  GDBusConnection *m_bus = nullptr;

  // glib thread only
  std::string m_sessionPath;
  guint m_sessionSignals = 0;
  guint m_screenSaverSignal = 0;
  GSource *m_pending = nullptr;
  bool m_clipboardEnabled = false;
  bool m_waitingForUnlock = false;
  unsigned int m_retryMs = 0;
  int m_unlockRetries = 0;
  guint m_sessions = 0;

  // the first SelectionOwnerChanged after Start reports the clipboard that
  // already existed, not a new copy (same as PortalRemoteDesktop)
  static constexpr int64_t kInitialSelectionWindowMs = 1500;
  std::atomic<bool> m_skipInitialSelection{false};
  int64_t m_sessionStartedMs = 0;
};

} // namespace deskflow
