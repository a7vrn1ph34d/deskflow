/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

// fork: not macOS -- an ordinary window, activated (on Wayland with the
// activation token the GUI was given)

#include "PopupWindow.h"

#include <QCursor>
#include <QGuiApplication>
#include <QScreen>
#include <QWidget>

#include <algorithm>

namespace deskflow::gui::clipboard::popup {

Qt::WindowFlags flags()
{
  return Qt::Window | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint;
}

void prepare(QWidget *)
{
}

void show(QWidget *popup)
{
  popup->show();
  popup->raise();
  popup->activateWindow();
}

void place(QWidget *popup, bool atPointer)
{
  const QPoint cursor = QCursor::pos();
  const QScreen *screen = QGuiApplication::screenAt(atPointer ? cursor : popup->geometry().center());
  if (screen == nullptr)
    screen = QGuiApplication::primaryScreen();
  const QRect area = screen->availableGeometry();
  QRect frame(atPointer ? cursor : popup->pos(), popup->size());
  if (frame.right() > area.right())
    frame.moveRight(area.right());
  if (frame.bottom() > area.bottom())
    frame.moveBottom(area.bottom());
  frame.moveLeft(std::max(frame.left(), area.left()));
  frame.moveTop(std::max(frame.top(), area.top()));
  popup->move(frame.topLeft());
}

void activateApp()
{
}

} // namespace deskflow::gui::clipboard::popup
