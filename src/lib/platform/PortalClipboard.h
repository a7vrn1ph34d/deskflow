/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "deskflow/IClipboard.h"

#include <QByteArray>

#include <libportal/portal.h>

namespace deskflow {

class EiClipboard;

class PortalClipboard
{
public:
  struct SupportedMime
  {
    const char *mime;
    IClipboard::Format format;
  };

  // Listed in preference order: richer formats first.
  // fork (clipboard v2): images travel as the PNG/JPEG bytes that were copied;
  // other image types are converted only when a program pastes them.
  static constexpr SupportedMime kSupportedMimes[] = {
      {"image/png", IClipboard::Format::PNG},
      {"image/jpeg", IClipboard::Format::JPEG},
      {"text/html", IClipboard::Format::HTML},
      {"text/plain;charset=utf-8", IClipboard::Format::Text},
      {"text/plain", IClipboard::Format::Text},
  };

  // fork: overall deadlines for one pipe transfer (not per chunk); runs on the
  // portal glib thread, never on the thread that forwards keys and mouse.
  static constexpr int kReadTimeoutMs = 2000;
  static constexpr int kWriteTimeoutMs = 2000;
  static constexpr qint64 kChunkBytes = 64 * 1024;

  static QByteArray formatMimeTypes(const char *const *mimeTypes);
  static const SupportedMime *findSupportedMime(const char *mime);
  static const SupportedMime *pickSupportedMime(const char *const *available);
  //! Bytes to hand a program asking for \p mime, converting images if needed
  static QByteArray bytesForMime(EiClipboard *cache, const char *mime);
  static QByteArray readSelectionBytes(XdpSession *session, const char *mime, qint64 maxBytes);

  /// Advertise the cache's formats to the portal selection.
  static void claimOwnership(EiClipboard *cache, XdpSession *session);

  /// Respond to a selection-transfer signal by writing the cache's bytes for
  /// \p mime to the portal-provided fd. Always calls write_done.
  static void serveSelectionTransfer(EiClipboard *cache, XdpSession *session, const char *mime, uint32_t serial);

  /// Read every supported format offered by the portal into the cache.
  /// Returns true if any data was deposited.
  static bool
  readSelectionIntoCache(EiClipboard *cache, XdpSession *session, const char *const *mimeTypes, qint64 maxBytes);

private:
  static QByteArray dibToBmp(const QByteArray &dib);
  static QByteArray bmpToDib(const QByteArray &bmp);
};

} // namespace deskflow
