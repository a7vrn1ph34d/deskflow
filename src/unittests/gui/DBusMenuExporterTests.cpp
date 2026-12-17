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
  void revisionUpdates();
  void aboutToShow();
  void hiddenSeparator();
  void vendorPropertyNoIcon();
  void noWatcher();

  void onLayoutUpdated(uint revision, int parent);

private:
  DBusMenuLayoutItem fetchLayout(int depth = -1, const QStringList &names = {});

  QString m_service;
  QMenu m_menu;
  SniTrayIcon *m_tray = nullptr;
  QAction *m_start = nullptr;
  QAction *m_stop = nullptr;
  QList<QPair<uint, int>> m_updates;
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

void DBusMenuExporterTests::revisionUpdates()
{
  QDBusInterface menu(m_service, QStringLiteral("/MenuBar"), QStringLiteral("com.canonical.dbusmenu"));
  const QDBusMessage reply = menu.call(QStringLiteral("GetLayout"), 0, 0, QStringList());
  QCOMPARE(reply.type(), QDBusMessage::ReplyMessage);
  const uint before = reply.arguments().at(0).toUInt();

  m_updates.clear();
  m_start->setText(QStringLiteral("Changed"));
  QTRY_VERIFY(!m_updates.isEmpty());
  QCOMPARE(m_updates.size(), 1); // coalesced into one signal
  QCOMPARE(m_updates.last().second, 0);
  QVERIFY(m_updates.last().first > before);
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

  // changing only the dynamic property publishes a new layout revision with the new value
  const qsizetype before = m_updates.size();
  action->setProperty("x-deskflow-link-card", QStringLiteral("{\"v\":2}"));
  QTRY_VERIFY(m_updates.size() > before);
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

QTEST_MAIN(DBusMenuExporterTests)
#include "DBusMenuExporterTests.moc"
