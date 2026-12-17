/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "DBusMenuExporter.h"

#include <QAction>
#include <QActionEvent>
#include <QActionGroup>
#include <QDBusMetaType>
#include <QDebug>
#include <QEvent>
#include <QMenu>

namespace {

// dbusmenu uses '_' for the mnemonic marker: && -> &, &x -> _x, and a literal
// underscore is doubled so it survives the client-side single-underscore pass.
QString dbusLabel(const QString &text)
{
  QString out;
  out.reserve(text.size());
  for (int i = 0; i < text.size(); ++i) {
    const QChar c = text.at(i);
    if (c == u'&') {
      if (i + 1 < text.size() && text.at(i + 1) == u'&') {
        out.append(u'&');
        ++i;
      } else if (i + 1 < text.size()) {
        out.append(u'_');
        out.append(text.at(++i));
      } else {
        out.append(u'&');
      }
    } else if (c == u'_') {
      out.append(u'_');
      out.append(u'_');
    } else {
      out.append(c);
    }
  }
  return out;
}

} // namespace

namespace deskflow::gui {

QDBusArgument &operator<<(QDBusArgument &argument, const DBusMenuItem &item)
{
  argument.beginStructure();
  argument << item.id;
  argument << item.properties;
  argument.endStructure();
  return argument;
}

const QDBusArgument &operator>>(const QDBusArgument &argument, DBusMenuItem &item)
{
  argument.beginStructure();
  argument >> item.id;
  argument >> item.properties;
  argument.endStructure();
  return argument;
}

QDBusArgument &operator<<(QDBusArgument &argument, const QList<DBusMenuItem> &items)
{
  argument.beginArray(qMetaTypeId<DBusMenuItem>());
  for (const DBusMenuItem &item : items)
    argument << item;
  argument.endArray();
  return argument;
}

const QDBusArgument &operator>>(const QDBusArgument &argument, QList<DBusMenuItem> &items)
{
  argument.beginArray();
  items.clear();
  while (!argument.atEnd()) {
    DBusMenuItem item;
    argument >> item;
    items.append(item);
  }
  argument.endArray();
  return argument;
}

QDBusArgument &operator<<(QDBusArgument &argument, const DBusMenuItemKeys &item)
{
  argument.beginStructure();
  argument << item.id;
  argument << item.properties;
  argument.endStructure();
  return argument;
}

const QDBusArgument &operator>>(const QDBusArgument &argument, DBusMenuItemKeys &item)
{
  argument.beginStructure();
  argument >> item.id;
  argument >> item.properties;
  argument.endStructure();
  return argument;
}

QDBusArgument &operator<<(QDBusArgument &argument, const QList<DBusMenuItemKeys> &items)
{
  argument.beginArray(qMetaTypeId<DBusMenuItemKeys>());
  for (const DBusMenuItemKeys &item : items)
    argument << item;
  argument.endArray();
  return argument;
}

const QDBusArgument &operator>>(const QDBusArgument &argument, QList<DBusMenuItemKeys> &items)
{
  argument.beginArray();
  items.clear();
  while (!argument.atEnd()) {
    DBusMenuItemKeys item;
    argument >> item;
    items.append(item);
  }
  argument.endArray();
  return argument;
}

QDBusArgument &operator<<(QDBusArgument &argument, const DBusMenuLayoutItem &item)
{
  argument.beginStructure();
  argument << item.id;
  argument << item.properties;
  // av: a variant-wrapped copy of each child keeps the recursive (ia{sv}av)
  // signature well-formed for clients like dbusMenu.js.
  argument.beginArray(qMetaTypeId<QDBusVariant>());
  for (const DBusMenuLayoutItem &child : item.children)
    argument << QDBusVariant(QVariant::fromValue(child));
  argument.endArray();
  argument.endStructure();
  return argument;
}

const QDBusArgument &operator>>(const QDBusArgument &argument, DBusMenuLayoutItem &item)
{
  argument.beginStructure();
  argument >> item.id;
  argument >> item.properties;
  argument.beginArray();
  while (!argument.atEnd()) {
    QDBusVariant variant;
    argument >> variant;
    // Received over the bus the child is still a QDBusArgument; qdbus_cast decodes either form.
    item.children.append(qdbus_cast<DBusMenuLayoutItem>(variant.variant()));
  }
  argument.endArray();
  argument.endStructure();
  return argument;
}

QDBusArgument &operator<<(QDBusArgument &argument, const DBusMenuEvent &event)
{
  argument.beginStructure();
  argument << event.id;
  argument << event.eventId;
  argument << event.data;
  argument << event.timestamp;
  argument.endStructure();
  return argument;
}

const QDBusArgument &operator>>(const QDBusArgument &argument, DBusMenuEvent &event)
{
  argument.beginStructure();
  argument >> event.id;
  argument >> event.eventId;
  argument >> event.data;
  argument >> event.timestamp;
  argument.endStructure();
  return argument;
}

QDBusArgument &operator<<(QDBusArgument &argument, const QList<DBusMenuEvent> &events)
{
  argument.beginArray(qMetaTypeId<DBusMenuEvent>());
  for (const DBusMenuEvent &event : events)
    argument << event;
  argument.endArray();
  return argument;
}

const QDBusArgument &operator>>(const QDBusArgument &argument, QList<DBusMenuEvent> &events)
{
  argument.beginArray();
  events.clear();
  while (!argument.atEnd()) {
    DBusMenuEvent event;
    argument >> event;
    events.append(event);
  }
  argument.endArray();
  return argument;
}

DBusMenuExporter::DBusMenuExporter(QMenu *menu, QObject *parent) : QDBusAbstractAdaptor(parent), m_menu(menu)
{
  // Register before registerObject() so QtDBus can build introspection/signatures.
  qDBusRegisterMetaType<DBusMenuItem>();
  qDBusRegisterMetaType<QList<DBusMenuItem>>();
  qDBusRegisterMetaType<DBusMenuItemKeys>();
  qDBusRegisterMetaType<QList<DBusMenuItemKeys>>();
  qDBusRegisterMetaType<DBusMenuLayoutItem>();
  qDBusRegisterMetaType<DBusMenuEvent>();
  qDBusRegisterMetaType<QList<DBusMenuEvent>>();

  m_timer = new QTimer(this);
  m_timer->setSingleShot(true);
  m_timer->setInterval(0);
  connect(m_timer, &QTimer::timeout, this, &DBusMenuExporter::flushUpdate);

  if (m_menu != nullptr) {
    installFilters(m_menu);
    installActionFilters(m_menu);
  }
}

uint DBusMenuExporter::version() const
{
  return 4;
}

QString DBusMenuExporter::textDirection() const
{
  return QStringLiteral("ltr");
}

QString DBusMenuExporter::status() const
{
  return QStringLiteral("normal");
}

QStringList DBusMenuExporter::iconThemePath() const
{
  return {};
}

void DBusMenuExporter::installFilters(QMenu *menu)
{
  if (menu == nullptr || m_filteredMenus.contains(menu))
    return;
  m_filteredMenus.insert(menu);
  menu->installEventFilter(this);
  const QList<QAction *> actions = menu->actions();
  for (QAction *action : actions) {
    if (action->menu() != nullptr)
      installFilters(action->menu());
  }
}

void DBusMenuExporter::installActionFilters(QMenu *menu)
{
  // A dynamic property change (x-... vendor properties) reaches only the action itself.
  // installEventFilter() on an object that already has this filter does not add it twice.
  const QList<QAction *> actions = menu->actions();
  for (QAction *action : actions) {
    action->installEventFilter(this);
    if (action->menu() != nullptr)
      installActionFilters(action->menu());
  }
}

bool DBusMenuExporter::eventFilter(QObject *obj, QEvent *event)
{
  switch (event->type()) {
  case QEvent::ActionAdded:
  case QEvent::ActionRemoved:
    scheduleLayoutUpdate();
    break;
  case QEvent::ActionChanged:
    // Text, enabled, visible, checked: the item's properties, not the menu's structure.
    schedulePropertyUpdate(static_cast<QActionEvent *>(event)->action());
    break;
  case QEvent::DynamicPropertyChange:
    if (static_cast<QDynamicPropertyChangeEvent *>(event)->propertyName().startsWith("x-"))
      schedulePropertyUpdate(qobject_cast<QAction *>(obj));
    break;
  default:
    break;
  }
  return false; // never consume the event
}

void DBusMenuExporter::scheduleLayoutUpdate()
{
  m_layoutDirty = true;
  // 0 ms single shot: many changes in one event loop turn produce one signal.
  m_timer->start();
}

void DBusMenuExporter::schedulePropertyUpdate(QAction *action)
{
  if (action == nullptr)
    return;
  m_changedActions.insert(action);
  m_timer->start();
}

void DBusMenuExporter::flushUpdate()
{
  installFilters(m_menu); // submenus added since the last pass
  installActionFilters(m_menu);

  // fork: property changes go out as ItemsPropertiesUpdated with only what changed, as
  // libdbusmenu-qt does. GNOME Shell's AppIndicator extension, on LayoutUpdated, re-reads only
  // "type" and "children-display" and keeps the other properties of items it already has, so
  // a new label or x-deskflow-link-card sent as a layout update never reached the menu
  // (2026-12-17: the latency card stood still while the menu was open).
  QList<DBusMenuItem> updated;
  QList<DBusMenuItemKeys> removed;
  for (QAction *action : std::as_const(m_changedActions)) {
    const int id = m_actionIds.value(action, 0);
    if (id == 0)
      continue; // never exported; a client gets it with the next layout
    const QVariantMap now = propertiesForAction(action, {});
    QVariantMap &before = m_exported[action];
    DBusMenuItem changed;
    changed.id = id;
    DBusMenuItemKeys gone;
    gone.id = id;
    for (auto it = now.cbegin(); it != now.cend(); ++it) {
      if (!before.contains(it.key()) || before.value(it.key()) != it.value())
        changed.properties.insert(it.key(), it.value());
    }
    for (auto it = before.cbegin(); it != before.cend(); ++it) {
      if (!now.contains(it.key()))
        gone.properties.append(it.key());
    }
    // Clients read these two with the layout and may rebuild the item for them.
    static const QStringList structural = {QStringLiteral("type"), QStringLiteral("children-display")};
    for (const QString &key : structural) {
      if (changed.properties.contains(key) || gone.properties.contains(key))
        m_layoutDirty = true;
    }
    before = now;
    if (!changed.properties.isEmpty())
      updated.append(changed);
    if (!gone.properties.isEmpty())
      removed.append(gone);
  }
  m_changedActions.clear();

  if (!updated.isEmpty() || !removed.isEmpty())
    Q_EMIT ItemsPropertiesUpdated(updated, removed);

  if (m_layoutDirty) {
    m_layoutDirty = false;
    ++m_revision;
    Q_EMIT LayoutUpdated(m_revision, 0);
  }
}

int DBusMenuExporter::idForAction(QAction *action)
{
  const auto it = m_actionIds.constFind(action);
  if (it != m_actionIds.constEnd())
    return it.value();

  const int id = m_nextId++;
  m_actionIds.insert(action, id);
  m_idActions.insert(id, action);
  // What a client sees when it first reads this item; later changes are sent against it.
  m_exported.insert(action, propertiesForAction(action, {}));
  connect(action, &QObject::destroyed, this, [this, action] { removeAction(action); });
  return id;
}

void DBusMenuExporter::removeAction(QAction *action)
{
  const int id = m_actionIds.take(action);
  if (id != 0)
    m_idActions.remove(id);
  m_exported.remove(action);
  m_changedActions.remove(action);
}

QAction *DBusMenuExporter::actionForId(int id) const
{
  return m_idActions.value(id, nullptr);
}

QMenu *DBusMenuExporter::menuForId(int id) const
{
  if (id == 0)
    return m_menu;
  QAction *action = actionForId(id);
  return action != nullptr ? action->menu() : nullptr;
}

QVariantMap DBusMenuExporter::propertiesForAction(QAction *action, const QStringList &names) const
{
  QVariantMap props;
  const auto put = [&](const QString &key, const QVariant &value) {
    if (names.isEmpty() || names.contains(key))
      props.insert(key, value);
  };

  if (action->isSeparator()) {
    put(QStringLiteral("type"), QStringLiteral("separator"));
    if (!action->isVisible())
      put(QStringLiteral("visible"), false); // e.g. the one under the hidden latency line
    return props;
  }

  put(QStringLiteral("label"), dbusLabel(action->text()));
  if (!action->isEnabled())
    put(QStringLiteral("enabled"), false);
  if (!action->isVisible())
    put(QStringLiteral("visible"), false);

  // fork: no icons; the tray menu looks like the macOS one, which has none.

  // fork: vendor properties ("x-..." in the dbusmenu spec) are the action's dynamic properties of
  // that name, e.g. x-deskflow-link-card, which a GNOME Shell extension draws as the latency card.
  const QList<QByteArray> dynamicNames = action->dynamicPropertyNames();
  for (const QByteArray &name : dynamicNames) {
    if (name.startsWith("x-"))
      put(QString::fromLatin1(name), action->property(name.constData()).toString());
  }

  if (action->isCheckable()) {
    const QActionGroup *group = action->actionGroup();
    const bool exclusive = group != nullptr && group->exclusionPolicy() != QActionGroup::ExclusionPolicy::None;
    put(QStringLiteral("toggle-type"), exclusive ? QStringLiteral("radio") : QStringLiteral("checkmark"));
    put(QStringLiteral("toggle-state"), action->isChecked() ? 1 : 0);
  }

  if (action->menu() != nullptr)
    put(QStringLiteral("children-display"), QStringLiteral("submenu"));

  return props;
}

QVariantMap DBusMenuExporter::propertiesForId(int id, const QStringList &names) const
{
  if (id == 0) {
    QVariantMap props;
    if (names.isEmpty() || names.contains(QStringLiteral("children-display")))
      props.insert(QStringLiteral("children-display"), QStringLiteral("submenu"));
    return props;
  }
  QAction *action = actionForId(id);
  return action != nullptr ? propertiesForAction(action, names) : QVariantMap();
}

DBusMenuLayoutItem DBusMenuExporter::buildLayoutItem(int id, int depth, const QStringList &names)
{
  DBusMenuLayoutItem item;
  item.id = id;
  item.properties = propertiesForId(id, names);
  if (depth == 0)
    return item;

  const int childDepth = depth > 0 ? depth - 1 : -1;
  QMenu *menu = menuForId(id);
  if (menu == nullptr)
    return item;
  const QList<QAction *> actions = menu->actions();
  for (QAction *action : actions)
    item.children.append(buildLayoutItem(idForAction(action), childDepth, names));
  return item;
}

uint DBusMenuExporter::GetLayout(int parentId, int recursionDepth, const QStringList &propertyNames, DBusMenuLayoutItem &layout)
{
  layout = buildLayoutItem(parentId, recursionDepth, propertyNames);
  return m_revision;
}

QList<DBusMenuItem> DBusMenuExporter::GetGroupProperties(const QList<int> &ids, const QStringList &propertyNames)
{
  QList<DBusMenuItem> result;
  for (int id : ids) {
    DBusMenuItem item;
    item.id = id;
    item.properties = propertiesForId(id, propertyNames);
    result.append(item);
  }
  return result;
}

QDBusVariant DBusMenuExporter::GetProperty(int id, const QString &name)
{
  const QVariantMap props = propertiesForId(id, {name});
  return QDBusVariant(props.value(name));
}

void DBusMenuExporter::Event(int id, const QString &eventId, const QDBusVariant &data, uint timestamp)
{
  Q_UNUSED(data)
  Q_UNUSED(timestamp)
  processEvent(id, eventId);
}

QList<int> DBusMenuExporter::EventGroup(const QList<DBusMenuEvent> &events)
{
  QList<int> errors;
  for (const DBusMenuEvent &event : events) {
    if (actionForId(event.id) == nullptr && menuForId(event.id) == nullptr) {
      errors.append(event.id);
      continue;
    }
    processEvent(event.id, event.eventId);
  }
  return errors;
}

bool DBusMenuExporter::AboutToShow(int id)
{
  const uint before = m_revision;
  QMenu *menu = menuForId(id);
  if (menu != nullptr)
    QMetaObject::invokeMethod(menu, "aboutToShow");
  // aboutToShow may have changed actions (e.g. the clipboard history item): publish that now,
  // so the shell fetches the new layout before it shows the menu.
  if (m_timer->isActive()) {
    m_timer->stop();
    flushUpdate();
  }
  return m_revision != before;
}

QList<int> DBusMenuExporter::AboutToShowGroup(const QList<int> &ids, QList<int> &idErrors)
{
  QList<int> updates;
  for (int id : ids) {
    QMenu *menu = menuForId(id);
    if (menu == nullptr) {
      idErrors.append(id);
      continue;
    }
    QMetaObject::invokeMethod(menu, "aboutToShow");
    updates.append(id);
  }
  return updates;
}

void DBusMenuExporter::processEvent(int id, const QString &eventId)
{
  if (eventId == QStringLiteral("clicked")) {
    QAction *action = actionForId(id);
    if (action != nullptr && action->isEnabled() && action->isVisible())
      QMetaObject::invokeMethod(action, &QAction::trigger, Qt::QueuedConnection);
    return;
  }
  if (eventId == QStringLiteral("opened") || eventId == QStringLiteral("closed")) {
    QMenu *menu = menuForId(id);
    if (menu != nullptr)
      QMetaObject::invokeMethod(menu, eventId == QStringLiteral("opened") ? "aboutToShow" : "aboutToHide");
  }
}

} // namespace deskflow::gui
