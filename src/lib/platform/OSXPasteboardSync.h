/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

// fork (clipboard v2): read and write the macOS general pasteboard with
// NSPasteboard as MIME-typed clipboard items. The UTI <-> MIME table lives in
// OSXPasteboardSync.mm; bytes travel as copied (no BMP or TIFF round trip).

#pragma once

#include "deskflow/ClipboardItem.h"

namespace deskflow::osx {

//! NSPasteboard.generalPasteboard.changeCount (cheap; any thread)
long pasteboardChangeCount();

//! Read the general pasteboard into a clipboard item: every type in the
//! table, with one image (PNG or JPEG as copied; TIFF/HEIC converted to PNG).
//! nspasteboard.org markers become item flags. nullptr if nothing in the
//! table is there. Safe to call off the main thread. \p changeCount receives
//! the change count the read belongs to.
ClipboardItemPtr readPasteboardItem(long &changeCount);

//! Replace the general pasteboard with \p item; concealed / transient items
//! get the nspasteboard.org markers, so clipboard managers skip them.
//! Returns the new change count.
long writePasteboardItem(const ClipboardItem &item);

} // namespace deskflow::osx
