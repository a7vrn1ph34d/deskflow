/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <QByteArray>
#include <QDBusAbstractAdaptor>
#include <QDBusArgument>
#include <QDBusObjectPath>
#include <QIcon>
#include <QList>
#include <QMetaType>
#include <QObject>
#include <QString>
#include <QSystemTrayIcon>

class QDBusServiceWatcher;
class QMenu;

namespace deskflow::gui {

class DBusMenuExporter;
class SniTrayIcon;

// (iiay) -- width, height, network-byte-order ARGB32 pixels
struct IconPixmap
{
  int width = 0;
  int height = 0;
  QByteArray data;
};

// (sa(iiay)ss)
struct ToolTip
{
  QString mainText;
  QList<IconPixmap> icon;
  QString title;
  QString description;
};


QDBusArgument &operator<<(QDBusArgument &argument, const IconPixmap &pix);
const QDBusArgument &operator>>(const QDBusArgument &argument, IconPixmap &pix);
QDBusArgument &operator<<(QDBusArgument &argument, const QList<IconPixmap> &pixmaps);
const QDBusArgument &operator>>(const QDBusArgument &argument, QList<IconPixmap> &pixmaps);
QDBusArgument &operator<<(QDBusArgument &argument, const ToolTip &tip);
const QDBusArgument &operator>>(const QDBusArgument &argument, ToolTip &tip);

//! D-Bus face of the item. No Activate method: GNOME's appindicator extension
//! checks Introspect for it and waits for a double click only when it is there.
//! QtDBus generates the introspection XML from this meta-object.
class SniTrayIconAdaptor : public QDBusAbstractAdaptor
{
  Q_OBJECT
  Q_CLASSINFO("D-Bus Interface", "org.kde.StatusNotifierItem")

  Q_PROPERTY(QString Category READ category)
  Q_PROPERTY(QString Id READ id)
  Q_PROPERTY(QString Title READ title)
  Q_PROPERTY(QString Status READ status)
  Q_PROPERTY(int WindowId READ windowId)
  Q_PROPERTY(QString IconName READ iconName)
  Q_PROPERTY(QList<deskflow::gui::IconPixmap> IconPixmap READ iconPixmap)
  Q_PROPERTY(QString IconThemePath READ iconThemePath)
  Q_PROPERTY(QString OverlayIconName READ overlayIconName)
  Q_PROPERTY(QList<deskflow::gui::IconPixmap> OverlayIconPixmap READ overlayIconPixmap)
  Q_PROPERTY(QString AttentionIconName READ attentionIconName)
  Q_PROPERTY(QList<deskflow::gui::IconPixmap> AttentionIconPixmap READ attentionIconPixmap)
  Q_PROPERTY(QString AttentionMovieName READ attentionMovieName)
  Q_PROPERTY(deskflow::gui::ToolTip ToolTip READ toolTip)
  Q_PROPERTY(bool ItemIsMenu READ itemIsMenu)
  Q_PROPERTY(QDBusObjectPath Menu READ menu)

public:
  explicit SniTrayIconAdaptor(SniTrayIcon *parent);

  QString category() const;
  QString id() const;
  QString title() const;
  QString status() const;
  int windowId() const;
  QString iconName() const;
  QList<IconPixmap> iconPixmap() const;
  QString iconThemePath() const;
  QString overlayIconName() const;
  QList<IconPixmap> overlayIconPixmap() const;
  QString attentionIconName() const;
  QList<IconPixmap> attentionIconPixmap() const;
  QString attentionMovieName() const;
  ToolTip toolTip() const;
  bool itemIsMenu() const;
  QDBusObjectPath menu() const;

public Q_SLOTS:
  void ContextMenu(int x, int y);
  void SecondaryActivate(int x, int y);
  void Scroll(int delta, const QString &orientation);
  void ProvideXdgActivationToken(const QString &token);

Q_SIGNALS:
  void NewTitle();
  void NewIcon();
  void NewAttentionIcon();
  void NewOverlayIcon();
  void NewToolTip();
  void NewStatus(const QString &status);

private:
  SniTrayIcon *m_item = nullptr;
};

//! Publishes a StatusNotifierItem (without Activate) and a dbusmenu on the
//! session bus, and registers it with org.kde.StatusNotifierWatcher.
class SniTrayIcon : public QObject
{
  Q_OBJECT

public:
  explicit SniTrayIcon(QObject *parent = nullptr);
  ~SniTrayIcon() override;

  void setIcon(const QIcon &icon);
  void setContextMenu(QMenu *menu);
  void show();

  // Values exposed by SniTrayIconAdaptor.
  QString category() const;
  QString id() const;
  QString title() const;
  QString status() const;
  int windowId() const;
  QString iconName() const;
  QList<IconPixmap> iconPixmap() const;
  QString iconThemePath() const;
  QString overlayIconName() const;
  QList<IconPixmap> overlayIconPixmap() const;
  QString attentionIconName() const;
  QList<IconPixmap> attentionIconPixmap() const;
  QString attentionMovieName() const;
  ToolTip toolTip() const;
  bool itemIsMenu() const;
  QDBusObjectPath menu() const;

  void contextMenu(int x, int y);
  void secondaryActivate(int x, int y);
  void scroll(int delta, const QString &orientation);
  void provideXdgActivationToken(const QString &token);

Q_SIGNALS:
  void activated(QSystemTrayIcon::ActivationReason reason);
  void newTitle();
  void newIcon();
  void newAttentionIcon();
  void newOverlayIcon();
  void newToolTip();
  void newStatus(const QString &status);

private:
  void registerWithWatcher();
  void unregister();

  QString m_serviceName;
  QIcon m_icon;
  QString m_iconName;
  QList<IconPixmap> m_iconPixmaps;
  QMenu *m_menu = nullptr;
  QObject *m_menuObject = nullptr;
  DBusMenuExporter *m_exporter = nullptr;
  SniTrayIconAdaptor *m_adaptor = nullptr;
  QDBusServiceWatcher *m_serviceWatcher = nullptr;
};

} // namespace deskflow::gui

// Q_DECLARE_METATYPE must be used at global scope, with qualified names.
Q_DECLARE_METATYPE(deskflow::gui::IconPixmap)
Q_DECLARE_METATYPE(QList<deskflow::gui::IconPixmap>)
Q_DECLARE_METATYPE(deskflow::gui::ToolTip)
