/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

// fork: not macOS -- the core presses the paste keys (ClipboardPopup sends
// clipPasteKey once the focus went back to the other window)

#include "PasteTarget.h"

namespace deskflow::gui::clipboard::paste {

bool postsKeysItself()
{
  return false;
}

void rememberFrontmost()
{
}

void restoreFrontmost()
{
}

void pasteIntoFrontmost(std::function<void(bool)> done)
{
  if (done)
    done(false);
}

} // namespace deskflow::gui::clipboard::paste
