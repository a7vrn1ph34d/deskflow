/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork contributors
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

namespace deskflow {

//! fork: Caps Lock sends F18 while the cursor is on a client (server/capsLockAsF18)
/*!
Deskflow does not forward lock keys (KeyState::isIgnoredKey), and macOS reports
Caps Lock as a toggle, so a client never sees a plain Caps Lock press. While the
cursor is on a client this maps Caps Lock to F18 in the HID system (the same
UserKeyMapping property `hidutil property --set` writes), and F18 is forwarded
like any key; the client decides what it means (HomeLab: switch the input
method between Chinese and English, as Caps Lock does on the Mac). Only this
one entry is added and removed; other user key mappings are kept.
*/
void setCapsLockAsF18(bool on);

} // namespace deskflow
