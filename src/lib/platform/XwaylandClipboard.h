/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace deskflow {

/*!
fork: the Wayland clipboard read and written as an X11 client of Xwayland.

GNOME's compositor keeps the X11 CLIPBOARD selection and the Wayland
clipboard in step both ways, and an X11 client may own or read the selection
without keyboard focus and without a remote desktop session. Every format is
offered and fetched lazily, one target per MIME type (measured on GNOME 50:
text, HTML, x-kde-passwordManagerHint and org.nspasteboard.TransientType from
one owner all reach Wayland programs). A GNOME Shell extension cannot do the
writing side: GJS cannot implement MetaSelectionSource's read_async.

The X connection belongs to one thread. The SelectionChannel-style calls
(read, set, write, writeDone) may come from any other thread; the callbacks
run on the X thread and must not call back into this object synchronously
(post them to another thread).

Large data goes in INCR chunks both ways. If Xwayland goes away the
connection is reopened (mutter starts Xwayland again when we connect).
*/
class XwaylandClipboard
{
public:
  //! the clipboard has a new owner offering \p mimeTypes; \p isOwner: it is us (set() took effect)
  using OwnerChanged = std::function<void(const std::vector<std::string> &mimeTypes, bool isOwner)>;
  //! a program pastes our clipboard as \p mimeType: call write(\p serial)
  using Transfer = std::function<void(const std::string &mimeType, uint32_t serial)>;

  XwaylandClipboard(OwnerChanged ownerChanged, Transfer transfer);
  ~XwaylandClipboard();
  XwaylandClipboard(const XwaylandClipboard &) = delete;
  XwaylandClipboard &operator=(const XwaylandClipboard &) = delete;

  //! True if an X display with the XFIXES extension can be opened
  static bool isAvailable();

  //! fd to read the clipboard as \p mimeType from (empty if it is not offered), or -1
  int read(const std::string &mimeType);
  //! own the clipboard, offering \p mimeTypes
  void set(const std::vector<std::string> &mimeTypes);
  //! fd to write the data for transfer \p serial to (close it when done), or -1
  int write(uint32_t serial);
  void writeDone(uint32_t serial, bool ok);

private:
  struct Impl;
  void run();
  void post(std::function<void()> command);

  OwnerChanged m_ownerChanged;
  Transfer m_transfer;
  std::mutex m_mutex;
  std::vector<std::function<void()>> m_commands;
  int m_wake[2] = {-1, -1};
  std::atomic<bool> m_quit{false};
  Impl *m_impl = nullptr; // X thread only
  std::thread m_thread;
};

} // namespace deskflow
