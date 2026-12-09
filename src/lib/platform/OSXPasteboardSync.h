/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

// fork (clipboard v2): read the macOS general pasteboard with NSPasteboard,
// keeping images as the PNG/JPEG bytes that were copied (no BMP conversion).

#pragma once

#include "deskflow/ClipboardSync.h"

#include <cstddef>

namespace deskflow::osx {

//! NSPasteboard.generalPasteboard.changeCount (cheap; any thread)
long pasteboardChangeCount();

//! Read the general pasteboard into a clipboard item: text, HTML and one
//! image (PNG or JPEG as copied; TIFF/HEIC converted to PNG). Images are
//! left out when the item would exceed \p maxBytes. Safe to call off the main
//! thread. \p changeCount receives the change count the read belongs to.
ClipboardItemPtr readPasteboardItem(size_t maxBytes, long &changeCount);

} // namespace deskflow::osx
