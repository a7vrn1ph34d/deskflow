/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

// fork: not macOS -- an ordinary frameless window, activated and placed by Qt

#include "PopupWindow.h"

#include <QCursor>
#include <QGuiApplication>
#include <QScreen>
#include <QWidget>

#include <algorithm>

namespace deskflow::gui::clipboard::popup {

namespace {

void keepOnScreen(QWidget *popup, QPoint topLeft)
{
  const QScreen *screen = QGuiApplication::screenAt(topLeft);
  if (screen == nullptr)
    screen = QGuiApplication::primaryScreen();
  const QRect area = screen->availableGeometry();
  QRect frame(topLeft, popup->size());
  if (frame.right() > area.right())
    frame.moveRight(area.right());
  if (frame.bottom() > area.bottom())
    frame.moveBottom(area.bottom());
  frame.moveLeft(std::max(frame.left(), area.left()));
  frame.moveTop(std::max(frame.top(), area.top()));
  popup->move(frame.topLeft());
}

} // namespace

Qt::WindowFlags flags()
{
  return Qt::Window | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint;
}

void prepare(QWidget *, std::function<void()>)
{
}

void show(QWidget *popup, const QRect &anchor)
{
  Q_UNUSED(anchor) // the tray icon's place is not known everywhere: at the pointer
  keepOnScreen(popup, QCursor::pos());
  popup->show();
  popup->raise();
  popup->activateWindow();
}

void hide(QWidget *popup)
{
  popup->hide();
}

void fitToContent(QWidget *popup)
{
  if (popup->isVisible())
    keepOnScreen(popup, popup->pos());
}

void holdOpen(bool)
{
}

bool hasNativeBackground()
{
  return false;
}

int rowHeight()
{
  return 24;
}

int cornerRadius()
{
  return 7;
}

} // namespace deskflow::gui::clipboard::popup
