/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

// fork: the window of the clipboard history popup.
// macOS: Maccy's FloatingPanel (ported in PopupWindowMac.mm): a
// non-activating panel that takes the keyboard while the app the user is in
// stays active, so Deskflow's other windows are never brought forward; glass
// or vibrancy behind, rounded, opened at the pointer inside the screen's
// visible frame, closed when it loses the keyboard (a click elsewhere). The
// popup's Qt widgets are embedded in it.
// Elsewhere: the popup widget is an ordinary frameless window, activated (on
// Wayland with the activation token the GUI was given), placed by Qt.

#pragma once

#include <QRect>
#include <Qt>

#include <functional>

class QWidget;

namespace deskflow::gui::clipboard::popup {

//! Window flags for the popup widget
Qt::WindowFlags flags();
//! Once, at the end of the popup widget's constructor; \p closed is called
//! when the window closes by itself (it lost the keyboard)
void prepare(QWidget *popup, std::function<void()> closed);
//! Show it with the keyboard focus: at the pointer, or (macOS) with its top-left
//! corner under \p anchor, the menu-bar icon (Maccy's PopupPosition.statusItem)
void show(QWidget *popup, const QRect &anchor = QRect());
//! Hide it (the keyboard goes back to the app the user was in)
void hide(QWidget *popup);
//! After the popup widget was resized: the window follows, its top edge
//! stays, and it is kept inside the screen
void fitToContent(QWidget *popup);
//! While a dialog of the popup is open the popup must not close when it
//! loses the keyboard; the dialog also needs Deskflow to be the active app
void holdOpen(bool held);
//! Whether macOS draws the background (the widgets are then transparent)
bool hasNativeBackground();
//! Maccy's metrics, which differ before macOS 26
int rowHeight();
int cornerRadius();

} // namespace deskflow::gui::clipboard::popup
