/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "deskflow/ClipboardItem.h"

#include <QByteArray>

#include <libportal/portal.h>

#include <string>
#include <string_view>
#include <vector>

class IClipboard;

namespace deskflow {

/*!
fork: the selection calls of a remote desktop session. The portal session
(libportal XdpSession) and mutter's own org.gnome.Mutter.RemoteDesktop session
(MutterRemoteDesktop) offer the same four calls, so the clipboard code below
works with either.
*/
class SelectionChannel
{
public:
  virtual ~SelectionChannel() = default;
  //! fd to read the current selection as \p mime from, or -1
  virtual int read(const char *mime) = 0;
  //! Offer the formats in \p mimeTypes (nullptr-terminated) as the selection
  virtual void set(const char *const *mimeTypes) = 0;
  //! fd to write the data for transfer \p serial to, or -1
  virtual int write(uint32_t serial) = 0;
  virtual void writeDone(uint32_t serial, bool ok) = 0;
};

//! SelectionChannel over a libportal session
class XdpSelectionChannel : public SelectionChannel
{
public:
  explicit XdpSelectionChannel(XdpSession *session) : m_session{session}
  {
  }
  int read(const char *mime) override
  {
    return xdp_session_selection_read(m_session, mime);
  }
  void set(const char *const *mimeTypes) override
  {
    xdp_session_set_selection(m_session, const_cast<const char **>(mimeTypes));
  }
  int write(uint32_t serial) override
  {
    return xdp_session_selection_write(m_session, serial);
  }
  void writeDone(uint32_t serial, bool ok) override
  {
    xdp_session_selection_write_done(m_session, serial, ok);
  }

private:
  XdpSession *m_session;
};

//! xdg-desktop-portal clipboard as ClipboardItems (fork, clipboard v2).
//! Reads, claims and transfers run on the portal glib thread, never on the
//! thread that forwards keys and mouse.
class PortalClipboard
{
public:
  //! Selection MIME type <-> item MIME type, richest first. Several selection
  //! types can map to one item type (aliases). A new format is one line here
  //! (and one in OSXPasteboardSync.mm).
  struct MimeMap
  {
    const char *selection;
    std::string_view item;
  };
  static constexpr MimeMap kMimes[] = {
      {"image/png", deskflow::mime::kPng},
      {"image/jpeg", deskflow::mime::kJpeg},
      {"text/html", deskflow::mime::kHtml},
      {"text/rtf", deskflow::mime::kRtf},
      {"application/rtf", deskflow::mime::kRtf},
      {"text/plain;charset=utf-8", deskflow::mime::kText},
      {"UTF8_STRING", deskflow::mime::kText},
      {"text/plain", deskflow::mime::kText},
  };
  //! Read (as PNG) only when the selection has none of the images above
  static constexpr const char *kOtherImageMimes[] = {"image/bmp", "image/tiff", "image/webp"};
  //! KDE / KeePassXC convention: the value "secret" marks a password
  static constexpr const char *kPasswordHintMime = "x-kde-passwordManagerHint";
  //! nspasteboard.org convention, also used on Linux (Handy's paste): don't share or record
  static constexpr const char *kTransientMime = "org.nspasteboard.TransientType";

  // fork: overall deadlines for one pipe transfer (not per chunk)
  static constexpr int kReadTimeoutMs = 2000;
  static constexpr int kWriteTimeoutMs = 2000;
  static constexpr qint64 kChunkBytes = 64 * 1024;

  static QByteArray formatMimeTypes(const char *const *mimeTypes);

  //! Everything the selection offers that is in kMimes, as one item; each
  //! read is capped at \p maxBytes. nullptr if nothing could be read.
  static ClipboardItemPtr readSelectionItem(SelectionChannel &channel, const char *const *mimeTypes, qint64 maxBytes);

  //! Advertise \p item's types as this session's selection
  static void claimOwnership(const ClipboardItemPtr &item, SelectionChannel &channel);

  //! Answer a selection-transfer signal with \p item's bytes for \p mime.
  //! Always calls write_done.
  static void serveSelectionTransfer(const ClipboardItemPtr &item, SelectionChannel &channel, const char *mime, uint32_t serial);

  //! Selection types offered for \p item: every alias of its reps, PNG and
  //! JPEG for any image, the password hint for concealed items
  static std::vector<const char *> mimesToOffer(const ClipboardItem &item);
  //! Bytes for a program asking for \p mime; images are converted if needed
  static QByteArray bytesForMime(const ClipboardItem &item, const char *mime);

  //! Old-protocol clipboard from an item: text, HTML and a bitmap converted
  //! from the item's image
  static void itemToLegacy(const ClipboardItem &item, IClipboard &clipboard);

  //! Re-encode an image; empty on failure
  static std::string convertImage(std::string_view bytes, std::string_view fromMime, std::string_view toMime);

private:
  static QByteArray readSelectionBytes(SelectionChannel &channel, const char *mime, qint64 maxBytes);
};

} // namespace deskflow
