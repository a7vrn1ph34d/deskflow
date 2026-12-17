/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <QDBusAbstractAdaptor>
#include <QDBusArgument>
#include <QDBusVariant>
#include <QEvent>
#include <QHash>
#include <QList>
#include <QMetaType>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariant>
#include <QVariantMap>

class QAction;
class QMenu;

namespace deskflow::gui {

// a(ia{sv})
struct DBusMenuItem
{
  int id = 0;
  QVariantMap properties;
};

// a(ias)
struct DBusMenuItemKeys
{
  int id = 0;
  QStringList properties;
};

// (ia{sv}av) -- children are variants so recursive types stay well-formed.
struct DBusMenuLayoutItem
{
  int id = 0;
  QVariantMap properties;
  QList<DBusMenuLayoutItem> children;
};

// (isvu)
struct DBusMenuEvent
{
  int id = 0;
  QString eventId;
  QDBusVariant data;
  uint timestamp = 0;
};


QDBusArgument &operator<<(QDBusArgument &argument, const DBusMenuItem &item);
const QDBusArgument &operator>>(const QDBusArgument &argument, DBusMenuItem &item);
QDBusArgument &operator<<(QDBusArgument &argument, const QList<DBusMenuItem> &items);
const QDBusArgument &operator>>(const QDBusArgument &argument, QList<DBusMenuItem> &items);
QDBusArgument &operator<<(QDBusArgument &argument, const DBusMenuItemKeys &item);
const QDBusArgument &operator>>(const QDBusArgument &argument, DBusMenuItemKeys &item);
QDBusArgument &operator<<(QDBusArgument &argument, const QList<DBusMenuItemKeys> &items);
const QDBusArgument &operator>>(const QDBusArgument &argument, QList<DBusMenuItemKeys> &items);
QDBusArgument &operator<<(QDBusArgument &argument, const DBusMenuLayoutItem &item);
const QDBusArgument &operator>>(const QDBusArgument &argument, DBusMenuLayoutItem &item);
QDBusArgument &operator<<(QDBusArgument &argument, const DBusMenuEvent &event);
const QDBusArgument &operator>>(const QDBusArgument &argument, DBusMenuEvent &event);
QDBusArgument &operator<<(QDBusArgument &argument, const QList<DBusMenuEvent> &events);
const QDBusArgument &operator>>(const QDBusArgument &argument, QList<DBusMenuEvent> &events);

//! Exports one QMenu (and its submenus) as com.canonical.dbusmenu on the object
//! this adaptor is registered on.
class DBusMenuExporter : public QDBusAbstractAdaptor
{
  Q_OBJECT
  Q_CLASSINFO("D-Bus Interface", "com.canonical.dbusmenu")

  Q_PROPERTY(uint Version READ version)
  Q_PROPERTY(QString TextDirection READ textDirection)
  Q_PROPERTY(QString Status READ status)
  Q_PROPERTY(QStringList IconThemePath READ iconThemePath)

public:
  explicit DBusMenuExporter(QMenu *menu, QObject *parent = nullptr);

  uint version() const;
  QString textDirection() const;
  QString status() const;
  QStringList iconThemePath() const;

public Q_SLOTS:
  uint GetLayout(int parentId, int recursionDepth, const QStringList &propertyNames, deskflow::gui::DBusMenuLayoutItem &layout);
  QList<deskflow::gui::DBusMenuItem> GetGroupProperties(const QList<int> &ids, const QStringList &propertyNames);
  QDBusVariant GetProperty(int id, const QString &name);
  void Event(int id, const QString &eventId, const QDBusVariant &data, uint timestamp);
  QList<int> EventGroup(const QList<deskflow::gui::DBusMenuEvent> &events);
  bool AboutToShow(int id);
  QList<int> AboutToShowGroup(const QList<int> &ids, QList<int> &idErrors);

Q_SIGNALS:
  void ItemsPropertiesUpdated(const QList<deskflow::gui::DBusMenuItem> &updated, const QList<deskflow::gui::DBusMenuItemKeys> &removed);
  void LayoutUpdated(uint revision, int parent);
  void ItemActivationRequested(int id, uint timestamp);

private:
  bool eventFilter(QObject *obj, QEvent *event) override;
  void installActionFilters(QMenu *menu);

  void installFilters(QMenu *menu);
  void scheduleLayoutUpdate();
  void schedulePropertyUpdate(QAction *action);
  void flushUpdate();
  void removeAction(QAction *action);
  int idForAction(QAction *action);
  QAction *actionForId(int id) const;
  QMenu *menuForId(int id) const;
  QVariantMap propertiesForAction(QAction *action, const QStringList &names) const;
  QVariantMap propertiesForId(int id, const QStringList &names) const;
  DBusMenuLayoutItem buildLayoutItem(int id, int depth, const QStringList &names);
  void processEvent(int id, const QString &eventId);

  QMenu *m_menu = nullptr;
  QHash<QAction *, int> m_actionIds;
  QHash<int, QAction *> m_idActions;
  int m_nextId = 1;
  uint m_revision = 0;
  QTimer *m_timer = nullptr;
  bool m_layoutDirty = false;
  QSet<QAction *> m_changedActions;
  QHash<QAction *, QVariantMap> m_exported; // properties as last sent to clients
  QSet<QMenu *> m_filteredMenus;
};

} // namespace deskflow::gui

// Q_DECLARE_METATYPE must be used at global scope, with qualified names.
Q_DECLARE_METATYPE(deskflow::gui::DBusMenuItem)
Q_DECLARE_METATYPE(QList<deskflow::gui::DBusMenuItem>)
Q_DECLARE_METATYPE(deskflow::gui::DBusMenuItemKeys)
Q_DECLARE_METATYPE(QList<deskflow::gui::DBusMenuItemKeys>)
Q_DECLARE_METATYPE(deskflow::gui::DBusMenuLayoutItem)
Q_DECLARE_METATYPE(deskflow::gui::DBusMenuEvent)
Q_DECLARE_METATYPE(QList<deskflow::gui::DBusMenuEvent>)
