/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "TrayIcon.h"

#include <QMenu>
#include <QStringList>
#include <QVariant>
#include <QVariantMap>

#ifdef Q_OS_LINUX
#include "SniTrayIcon.h"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCall>
#endif

namespace deskflow::gui {

TrayIcon::TrayIcon(QObject *parent) : QObject(parent)
{
#ifdef Q_OS_LINUX
  // DESKFLOW_QT_TRAY=1 forces Qt's SNI (which always has Activate) for troubleshooting.
  // Without a session bus there is nowhere to publish our own item, so fall back too.
  if (qEnvironmentVariable("DESKFLOW_QT_TRAY") != "1" && QDBusConnection::sessionBus().isConnected()) {
    m_sni = new SniTrayIcon(this);
    connect(m_sni, &SniTrayIcon::activated, this, &TrayIcon::activated);
    return;
  }
#endif
  m_qt = new QSystemTrayIcon(this);
  connect(m_qt, &QSystemTrayIcon::activated, this, &TrayIcon::activated);
}

void TrayIcon::setIcon(const QIcon &icon)
{
  if (m_qt != nullptr) {
    m_qt->setIcon(icon);
#ifdef Q_OS_LINUX
  } else if (m_sni != nullptr) {
    m_sni->setIcon(icon);
#endif
  }
}

void TrayIcon::setContextMenu(QMenu *menu)
{
  if (m_qt != nullptr) {
    m_qt->setContextMenu(menu);
#ifdef Q_OS_LINUX
  } else if (m_sni != nullptr) {
    m_sni->setContextMenu(menu);
#endif
  }
}

void TrayIcon::show()
{
  if (m_qt != nullptr) {
    m_qt->show();
#ifdef Q_OS_LINUX
  } else if (m_sni != nullptr) {
    m_sni->show();
#endif
  }
}

QRect TrayIcon::geometry() const
{
  return m_qt != nullptr ? m_qt->geometry() : QRect();
}

void TrayIcon::showMessage(const QString &title, const QString &message)
{
#ifdef Q_OS_LINUX
  if (m_sni != nullptr) {
    QDBusMessage notify = QDBusMessage::createMethodCall(
        QStringLiteral("org.freedesktop.Notifications"), QStringLiteral("/org/freedesktop/Notifications"),
        QStringLiteral("org.freedesktop.Notifications"), QStringLiteral("Notify")
    );
    notify << QStringLiteral("Deskflow") // app_name
        << 0u                            // replaces_id
        << QStringLiteral("org.deskflow.deskflow") // app_icon
        << title                         // summary
        << message                       // body
        << QStringList()                 // actions
        << QVariantMap()                 // hints
        << -1;                           // expire_timeout
    QDBusConnection::sessionBus().asyncCall(notify);
    return;
  }
#endif
  if (m_qt != nullptr)
    m_qt->showMessage(title, message);
}

} // namespace deskflow::gui
