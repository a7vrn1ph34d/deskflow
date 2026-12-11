/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "platform/RemoteDesktop.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <gio/gio.h>

class IEventQueue;
class Thread;

namespace deskflow {

class EiComputer;
class XwaylandClipboard;

/*!
fork: the Deskflow client on GNOME without a remote desktop session.

The relayed keyboard, mouse and touchpad are kernel devices (UhidKeyboard,
UinputPointer, UinputTouchpad), so the only things a remote desktop session
still gave were the clipboard and the desktop's size, and it kept GNOME's
screen sharing indicator in the top bar the whole time. Instead:

- the clipboard goes through Xwayland (XwaylandClipboard): mutter keeps the
  X11 and Wayland clipboards in step, with every format and its markers;
- the desktop's size comes from org.gnome.Mutter.DisplayConfig and its
  MonitorsChanged signal.

A GNOME Shell extension was tried for the clipboard first: GJS cannot
implement MetaSelectionSource's read_async, so it could only offer one format.

Clipboard work runs on a private GMainContext in its own thread (the
PortalClipboard helpers block on pipes); the X connection has a thread of
its own inside XwaylandClipboard.
*/
class GnomeDesktop : public IRemoteDesktop
{
public:
  GnomeDesktop(EiComputer *computer, IEventQueue *events);
  ~GnomeDesktop() override;
  GnomeDesktop(const GnomeDesktop &) = delete;
  GnomeDesktop &operator=(const GnomeDesktop &) = delete;

  void claimClipboard() const override;

  //! True on GNOME (DisplayConfig on the session bus) with Xwayland reachable
  static bool isUsable();
  //! false for the test client and when client/shareClipboard is false
  static bool sharesClipboard();

  //! Data of EventTypes::DesktopShapeChanged: the desktop's logical extents
  struct Shape
  {
    static Shape *alloc(int32_t x, int32_t y, int32_t w, int32_t h);
    int32_t x;
    int32_t y;
    int32_t w; //!< right edge (x + width of the rightmost monitor)
    int32_t h; //!< bottom edge
  };

private:
  void glibThread(const void *);
  void readShape();
  void claimClipboardNow();
  void ownerChanged(const std::vector<std::string> &mimeTypes, bool isOwner);
  void transfer(const std::string &mimeType, uint32_t serial);
  //! run \p job on the glib thread
  void invoke(std::function<void()> job) const;

  EiComputer *m_computer;
  IEventQueue *m_events;

  GMainContext *m_context = nullptr;
  GMainLoop *m_loop = nullptr;
  Thread *m_thread = nullptr;
  GDBusConnection *m_bus = nullptr;

  guint m_monitorsSignal = 0; // glib thread only
  std::unique_ptr<XwaylandClipboard> m_clipboard;
};

} // namespace deskflow
