/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

// fork: the window the clipboard history popup was opened over, and the
// paste into it. macOS: the app in front is remembered, made frontmost again
// when the popup closes, and gets ⌘V (posted with only ⌘ set, so keys still
// held from ⌥↩ do not change it). Elsewhere the compositor gives the focus
// back and the core presses the keys (no way for a Wayland client to).

#pragma once

#include <functional>

namespace deskflow::gui::clipboard::paste {

//! Whether this GUI posts the paste keys itself
bool postsKeysItself();
//! Before the popup takes the focus
void rememberFrontmost();
//! After the popup closed
void restoreFrontmost();
//! Press the paste keys in the remembered app once it is frontmost again
//! (within a second); \p done gets whether they were pressed
void pasteIntoFrontmost(std::function<void(bool)> done);

} // namespace deskflow::gui::clipboard::paste
