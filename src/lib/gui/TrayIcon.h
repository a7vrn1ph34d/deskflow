/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <QIcon>
#include <QObject>
#include <QRect>
#include <QString>
#include <QSystemTrayIcon>

class QMenu;

#ifdef Q_OS_LINUX
namespace deskflow::gui {
class SniTrayIcon;
} // namespace deskflow::gui
#endif

namespace deskflow::gui {

//! The tray icon. QSystemTrayIcon everywhere except Linux, where Deskflow exports its own
//! StatusNotifierItem without Activate so GNOME opens the menu on the first click.
class TrayIcon : public QObject
{
  Q_OBJECT

public:
  explicit TrayIcon(QObject *parent = nullptr);

  void setIcon(const QIcon &icon);
  void setContextMenu(QMenu *menu);
  void show();
  QRect geometry() const; // QRect() on the Linux backend
  void showMessage(const QString &title, const QString &message);

Q_SIGNALS:
  void activated(QSystemTrayIcon::ActivationReason reason);

private:
  QSystemTrayIcon *m_qt = nullptr; // non-Linux, or Linux with DESKFLOW_QT_TRAY=1
#ifdef Q_OS_LINUX
  SniTrayIcon *m_sni = nullptr;
#endif
};

} // namespace deskflow::gui
