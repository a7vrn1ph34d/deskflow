/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

// Run with: dbus-run-session -- env QT_QPA_PLATFORM=offscreen ./DBusMenuExporterTests
// The private session bus has no StatusNotifierWatcher, which is also a test case.

#include "gui/DBusMenuExporter.h"
#include "gui/SniTrayIcon.h"

#include <QAction>
#include <QCoreApplication>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusInterface>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusReply>
#include <QDBusVariant>
#include <QIcon>
#include <QMenu>
#include <QPixmap>
#include <QSignalSpy>
#include <QTest>

using namespace deskflow::gui;

class DBusMenuExporterTests : public QObject
{
  Q_OBJECT

private Q_SLOTS:
  void initTestCase();
  void itemIntrospection();
  void layout();
  void clickedEvents();
  void propertyUpdates();
  void layoutUpdates();
  void removedProperty();
  void aboutToShow();
  void hiddenSeparator();
  void vendorPropertyNoIcon();
  void noWatcher();

  void onLayoutUpdated(uint revision, int parent);
  void onItemsPropertiesUpdated(const QDBusMessage &message);

private:
  DBusMenuLayoutItem fetchLayout(int depth = -1, const QStringList &names = {});

  QString m_service;
  QMenu m_menu;
  SniTrayIcon *m_tray = nullptr;
  QAction *m_start = nullptr;
  QAction *m_stop = nullptr;
  QList<QPair<uint, int>> m_updates;
  QList<QPair<QList<DBusMenuItem>, QList<DBusMenuItemKeys>>> m_propUpdates;
};

void DBusMenuExporterTests::initTestCase()
{
  QVERIFY(QDBusConnection::sessionBus().isConnected());
  m_service = QStringLiteral("org.kde.StatusNotifierItem-%1-1").arg(QCoreApplication::applicationPid());

  m_start = m_menu.addAction(QStringLiteral("&Start"));
  m_stop = m_menu.addAction(QStringLiteral("Stop"));
  m_stop->setEnabled(false);
  m_menu.addSeparator();
  QAction *hidden = m_menu.addAction(QStringLiteral("Hidden"));
  hidden->setVisible(false);
  QAction *check = m_menu.addAction(QStringLiteral("Check"));
  check->setCheckable(true);
  check->setChecked(true);
  QMenu *more = m_menu.addMenu(QStringLiteral("More"));
  more->addAction(QStringLiteral("Inner"));

  m_tray = new SniTrayIcon(this);
  m_tray->setContextMenu(&m_menu);

  QDBusConnection::sessionBus().connect(
      m_service, QStringLiteral("/MenuBar"), QStringLiteral("com.canonical.dbusmenu"),
      QStringLiteral("LayoutUpdated"), this, SLOT(onLayoutUpdated(uint,int))
  );
  QDBusConnection::sessionBus().connect(
      m_service, QStringLiteral("/MenuBar"), QStringLiteral("com.canonical.dbusmenu"),
      QStringLiteral("ItemsPropertiesUpdated"), this, SLOT(onItemsPropertiesUpdated(QDBusMessage))
  );
}

DBusMenuLayoutItem DBusMenuExporterTests::fetchLayout(int depth, const QStringList &names)
{
  QDBusInterface menu(m_service, QStringLiteral("/MenuBar"), QStringLiteral("com.canonical.dbusmenu"));
  const QDBusMessage reply = menu.call(QStringLiteral("GetLayout"), 0, depth, names); // parentId 0 = root
  if (reply.type() != QDBusMessage::ReplyMessage || reply.arguments().size() < 2)
    return {};
  // qdbus_cast handles both a raw QDBusArgument and an already-decoded variant.
  return qdbus_cast<DBusMenuLayoutItem>(reply.arguments().at(1));
}

void DBusMenuExporterTests::itemIntrospection()
{
  QDBusInterface intro(m_service, QStringLiteral("/StatusNotifierItem"),
                       QStringLiteral("org.freedesktop.DBus.Introspectable"));
  QVERIFY(intro.isValid());
  QDBusReply<QString> reply = intro.call(QStringLiteral("Introspect"));
  QVERIFY(reply.isValid());
  const QString xml = reply.value();

  QVERIFY(xml.contains(QStringLiteral("name=\"ContextMenu\"")));
  QVERIFY(xml.contains(QStringLiteral("name=\"SecondaryActivate\"")));
  QVERIFY(xml.contains(QStringLiteral("name=\"Scroll\"")));
  QVERIFY(xml.contains(QStringLiteral("name=\"ProvideXdgActivationToken\"")));
  QVERIFY2(!xml.contains(QStringLiteral("name=\"Activate\"")), qPrintable(xml));

  QDBusInterface item(m_service, QStringLiteral("/StatusNotifierItem"),
                      QStringLiteral("org.kde.StatusNotifierItem"));
  QVERIFY(item.isValid());
  QCOMPARE(item.property("ItemIsMenu").toBool(), true);
  QCOMPARE(item.property("Id").toString(), QStringLiteral("Deskflow"));
  QCOMPARE(item.property("Category").toString(), QStringLiteral("ApplicationStatus"));
  QCOMPARE(item.property("Status").toString(), QStringLiteral("Active"));
  QCOMPARE(item.property("IconThemePath").toString(), QString());
  QCOMPARE(item.property("Menu").value<QDBusObjectPath>().path(), QStringLiteral("/MenuBar"));
}

void DBusMenuExporterTests::layout()
{
  const DBusMenuLayoutItem root = fetchLayout();
  QCOMPARE(root.id, 0);
  QCOMPARE(root.properties.value(QStringLiteral("children-display")).toString(), QStringLiteral("submenu"));
  QCOMPARE(root.children.size(), 6); // returns from the test on mismatch, before any at()

  const DBusMenuLayoutItem &start = root.children.at(0);
  QCOMPARE(start.properties.value(QStringLiteral("label")).toString(), QStringLiteral("_Start"));
  QVERIFY(!start.properties.contains(QStringLiteral("enabled")));

  const DBusMenuLayoutItem &stop = root.children.at(1);
  QCOMPARE(stop.properties.value(QStringLiteral("label")).toString(), QStringLiteral("Stop"));
  QVERIFY(stop.properties.contains(QStringLiteral("enabled")));
  QVERIFY(!stop.properties.value(QStringLiteral("enabled")).toBool());

  const DBusMenuLayoutItem &separator = root.children.at(2);
  QCOMPARE(separator.properties.value(QStringLiteral("type")).toString(), QStringLiteral("separator"));

  const DBusMenuLayoutItem &hidden = root.children.at(3);
  QCOMPARE(hidden.properties.value(QStringLiteral("label")).toString(), QStringLiteral("Hidden"));
  QVERIFY(hidden.properties.contains(QStringLiteral("visible")));
  QVERIFY(!hidden.properties.value(QStringLiteral("visible")).toBool());

  const DBusMenuLayoutItem &check = root.children.at(4);
  QCOMPARE(check.properties.value(QStringLiteral("label")).toString(), QStringLiteral("Check"));
  QCOMPARE(check.properties.value(QStringLiteral("toggle-type")).toString(), QStringLiteral("checkmark"));
  QCOMPARE(check.properties.value(QStringLiteral("toggle-state")).toInt(), 1);

  const DBusMenuLayoutItem &more = root.children.at(5);
  QCOMPARE(more.properties.value(QStringLiteral("label")).toString(), QStringLiteral("More"));
  QCOMPARE(more.properties.value(QStringLiteral("children-display")).toString(), QStringLiteral("submenu"));
  QCOMPARE(more.children.size(), 1);
  QCOMPARE(more.children.at(0).properties.value(QStringLiteral("label")).toString(), QStringLiteral("Inner"));

  // recursionDepth 0 means "this node only".
  const DBusMenuLayoutItem shallow = fetchLayout(0);
  QVERIFY(shallow.children.isEmpty());
}

void DBusMenuExporterTests::clickedEvents()
{
  const DBusMenuLayoutItem root = fetchLayout();
  QVERIFY(root.children.size() >= 2);
  const int startId = root.children.at(0).id;
  const int stopId = root.children.at(1).id;
  QVERIFY(startId > 0);

  QSignalSpy startSpy(m_start, &QAction::triggered);
  QSignalSpy stopSpy(m_stop, &QAction::triggered);
  QDBusInterface menu(m_service, QStringLiteral("/MenuBar"), QStringLiteral("com.canonical.dbusmenu"));
  const QVariant data = QVariant::fromValue(QDBusVariant(QVariant(0)));

  QDBusMessage reply = menu.call(QStringLiteral("Event"), startId, QStringLiteral("clicked"), data, 0u);
  QCOMPARE(reply.type(), QDBusMessage::ReplyMessage);
  QTRY_COMPARE(startSpy.count(), 1);

  reply = menu.call(QStringLiteral("Event"), stopId, QStringLiteral("clicked"), data, 0u);
  QCOMPARE(reply.type(), QDBusMessage::ReplyMessage);
  QTest::qWait(50);
  QCOMPARE(stopSpy.count(), 0);
}

void DBusMenuExporterTests::propertyUpdates()
{
  const DBusMenuLayoutItem root = fetchLayout();
  QVERIFY(!root.children.isEmpty());
  const int startId = root.children.at(0).id;
  QTest::qWait(10); // let any pending update go out first
  m_updates.clear();
  m_propUpdates.clear();

  // A text change is sent as that one property, not as a new layout: GNOME Shell's AppIndicator
  // extension keeps the label of an item it already has when only LayoutUpdated arrives.
  m_start->setText(QStringLiteral("Changed"));
  QTRY_COMPARE(m_propUpdates.size(), 1);
  const QList<DBusMenuItem> updated = m_propUpdates.first().first;
  QCOMPARE(updated.size(), 1);
  QCOMPARE(updated.first().id, startId);
  QCOMPARE(updated.first().properties.keys(), QStringList{QStringLiteral("label")});
  QCOMPARE(updated.first().properties.value(QStringLiteral("label")).toString(), QStringLiteral("Changed"));
  QVERIFY(m_propUpdates.first().second.isEmpty());
  QTest::qWait(50);
  QCOMPARE(m_propUpdates.size(), 1); // one change, one signal
  QVERIFY(m_updates.isEmpty());      // and no layout update

  m_start->setText(QStringLiteral("&Start"));
  QTRY_COMPARE(m_propUpdates.size(), 2);
  QCOMPARE(m_propUpdates.last().first.first().properties.value(QStringLiteral("label")).toString(),
           QStringLiteral("_Start"));
}

void DBusMenuExporterTests::layoutUpdates()
{
  QDBusInterface menu(m_service, QStringLiteral("/MenuBar"), QStringLiteral("com.canonical.dbusmenu"));
  const QDBusMessage reply = menu.call(QStringLiteral("GetLayout"), 0, 0, QStringList());
  QCOMPARE(reply.type(), QDBusMessage::ReplyMessage);
  const uint before = reply.arguments().at(0).toUInt();
  QTest::qWait(10);
  m_updates.clear();

  QAction *added = m_menu.addAction(QStringLiteral("Added"));
  QTRY_COMPARE(m_updates.size(), 1);
  QCOMPARE(m_updates.last().second, 0);
  QVERIFY(m_updates.last().first > before);

  m_menu.removeAction(added);
  QTRY_COMPARE(m_updates.size(), 2);
  delete added;
}

void DBusMenuExporterTests::removedProperty()
{
  const DBusMenuLayoutItem root = fetchLayout();
  QVERIFY(root.children.size() >= 2);
  const int stopId = root.children.at(1).id;
  QTest::qWait(10);
  m_propUpdates.clear();

  // "enabled" is sent only when false, so enabling the item removes the property.
  m_stop->setEnabled(true);
  QTRY_COMPARE(m_propUpdates.size(), 1);
  QVERIFY(m_propUpdates.first().first.isEmpty());
  const QList<DBusMenuItemKeys> removed = m_propUpdates.first().second;
  QCOMPARE(removed.size(), 1);
  QCOMPARE(removed.first().id, stopId);
  QCOMPARE(removed.first().properties, QStringList{QStringLiteral("enabled")});

  m_stop->setEnabled(false);
  QTRY_COMPARE(m_propUpdates.size(), 2);
  const QList<DBusMenuItem> updated = m_propUpdates.last().first;
  QCOMPARE(updated.size(), 1);
  QVERIFY(updated.first().properties.contains(QStringLiteral("enabled")));
  QVERIFY(!updated.first().properties.value(QStringLiteral("enabled")).toBool());
}

void DBusMenuExporterTests::aboutToShow()
{
  QSignalSpy aboutSpy(&m_menu, &QMenu::aboutToShow);
  QDBusInterface menu(m_service, QStringLiteral("/MenuBar"), QStringLiteral("com.canonical.dbusmenu"));
  QDBusReply<bool> needUpdate = menu.call(QStringLiteral("AboutToShow"), 0);
  QVERIFY(needUpdate.isValid());
  QCOMPARE(aboutSpy.count(), 1);
}

void DBusMenuExporterTests::hiddenSeparator()
{
  QAction *separator = m_menu.addSeparator();
  separator->setVisible(false);
  QTest::qWait(10); // let the 0 ms layout timer run
  const DBusMenuLayoutItem root = fetchLayout();
  QVERIFY(!root.children.isEmpty());
  const DBusMenuLayoutItem &last = root.children.last();
  QCOMPARE(last.properties.value(QStringLiteral("type")).toString(), QStringLiteral("separator"));
  QVERIFY(last.properties.contains(QStringLiteral("visible")));
  QVERIFY(!last.properties.value(QStringLiteral("visible")).toBool());
  m_menu.removeAction(separator);
  delete separator;
}

void DBusMenuExporterTests::vendorPropertyNoIcon()
{
  QPixmap pixmap(16, 16);
  pixmap.fill(Qt::red);
  QAction *action = m_menu.addAction(QIcon(pixmap), QStringLiteral("Card"));
  action->setProperty("x-deskflow-link-card", QStringLiteral("{\"v\":1}"));
  QTest::qWait(10);
  DBusMenuLayoutItem root = fetchLayout();
  QVERIFY(!root.children.isEmpty());
  QVariantMap props = root.children.last().properties;
  QCOMPARE(props.value(QStringLiteral("label")).toString(), QStringLiteral("Card"));
  QVERIFY(!props.contains(QStringLiteral("icon-data"))); // no icons, as on macOS
  QVERIFY(!props.contains(QStringLiteral("icon-name")));
  QCOMPARE(props.value(QStringLiteral("x-deskflow-link-card")).toString(), QStringLiteral("{\"v\":1}"));

  // changing only the dynamic property sends that property alone, not a new layout
  const int cardId = root.children.last().id;
  QTest::qWait(10);
  m_updates.clear();
  m_propUpdates.clear();
  action->setProperty("x-deskflow-link-card", QStringLiteral("{\"v\":2}"));
  QTRY_COMPARE(m_propUpdates.size(), 1);
  const QList<DBusMenuItem> updated = m_propUpdates.first().first;
  QCOMPARE(updated.size(), 1);
  QCOMPARE(updated.first().id, cardId);
  QCOMPARE(updated.first().properties.keys(), QStringList{QStringLiteral("x-deskflow-link-card")});
  QCOMPARE(updated.first().properties.value(QStringLiteral("x-deskflow-link-card")).toString(),
           QStringLiteral("{\"v\":2}"));
  QTest::qWait(50);
  QVERIFY(m_updates.isEmpty());
  root = fetchLayout();
  props = root.children.last().properties;
  QCOMPARE(props.value(QStringLiteral("x-deskflow-link-card")).toString(), QStringLiteral("{\"v\":2}"));

  m_menu.removeAction(action);
  delete action;
}

void DBusMenuExporterTests::noWatcher()
{
  QDBusConnectionInterface *bus = QDBusConnection::sessionBus().interface();
  QVERIFY(bus != nullptr);
  QVERIFY(!bus->isServiceRegistered(QStringLiteral("org.kde.StatusNotifierWatcher")));

  // The item is still fully usable without a watcher.
  QDBusInterface item(m_service, QStringLiteral("/StatusNotifierItem"),
                      QStringLiteral("org.kde.StatusNotifierItem"));
  QVERIFY(item.isValid());
  QCOMPARE(item.property("Title").toString(), QStringLiteral("Deskflow"));
}

void DBusMenuExporterTests::onLayoutUpdated(uint revision, int parent)
{
  m_updates.append(qMakePair(revision, parent));
}

void DBusMenuExporterTests::onItemsPropertiesUpdated(const QDBusMessage &message)
{
  const QList<QVariant> args = message.arguments();
  if (args.size() < 2)
    return;
  m_propUpdates.append(qMakePair(qdbus_cast<QList<DBusMenuItem>>(args.at(0)),
                                 qdbus_cast<QList<DBusMenuItemKeys>>(args.at(1))));
}

QTEST_MAIN(DBusMenuExporterTests)
#include "DBusMenuExporterTests.moc"
