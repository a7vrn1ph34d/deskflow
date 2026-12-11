/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

// fork: how the clipboard history popup window is shown. macOS: a panel
// that takes the keyboard without activating Deskflow, like Spotlight or
// Maccy -- the app the user is in stays active, and Deskflow's other windows
// (the main window) are not brought forward; placed inside the visible frame
// of the screen under the pointer. Elsewhere: an ordinary activated window,
// placed by Qt.

#pragma once

#include <Qt>

class QWidget;

namespace deskflow::gui::clipboard::popup {

//! Window flags for the popup
Qt::WindowFlags flags();
//! Once, after the popup widget is built
void prepare(QWidget *popup);
//! Show it with the keyboard focus; \p atPointer places it at the pointer
//! first, otherwise it is only kept on its screen (after a resize)
void show(QWidget *popup);
//! Keep it inside the screen; \p atPointer moves its top-left corner to the
//! pointer first
void place(QWidget *popup, bool atPointer);
//! Before a dialog of the popup: a dialog needs Deskflow to be the active app
void activateApp();

} // namespace deskflow::gui::clipboard::popup
