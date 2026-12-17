/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "SniTrayIcon.h"

#include "DBusMenuExporter.h"

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCall>
#include <QDBusServiceWatcher>
#include <QDBusMetaType>
#include <QDebug>
#include <QIcon>
#include <QImage>
#include <QMenu>
#include <QPixmap>
#include <QtEndian>

namespace {

QList<deskflow::gui::IconPixmap> pixmapsFromIcon(const QIcon &icon)
{
  QList<deskflow::gui::IconPixmap> result;
  QList<QSize> sizes = icon.availableSizes();
  if (sizes.isEmpty()) {
    sizes = {QSize(16, 16), QSize(22, 22), QSize(24, 24), QSize(32, 32), QSize(48, 48), QSize(64, 64)};
  }
  for (const QSize &size : sizes) {
    if (size.isEmpty() || size.width() > 256 || size.height() > 256)
      continue;
    const QImage image = icon.pixmap(size).toImage().convertToFormat(QImage::Format_ARGB32);
    if (image.isNull())
      continue;

    deskflow::gui::IconPixmap pix;
    pix.width = image.width();
    pix.height = image.height();
    const qsizetype bytes = image.sizeInBytes();
    pix.data.resize(bytes);
    const auto *src = reinterpret_cast<const quint32 *>(image.constBits());
    auto *dst = reinterpret_cast<quint32 *>(pix.data.data());
    for (qsizetype i = 0; i < bytes / 4; ++i)
      dst[i] = qToBigEndian(src[i]); // network byte order ARGB32
    result.append(pix);
  }
  return result;
}

} // namespace

namespace deskflow::gui {

QDBusArgument &operator<<(QDBusArgument &argument, const IconPixmap &pix)
{
  argument.beginStructure();
  argument << pix.width;
  argument << pix.height;
  argument << pix.data;
  argument.endStructure();
  return argument;
}

const QDBusArgument &operator>>(const QDBusArgument &argument, IconPixmap &pix)
{
  argument.beginStructure();
  argument >> pix.width;
  argument >> pix.height;
  argument >> pix.data;
  argument.endStructure();
  return argument;
}

QDBusArgument &operator<<(QDBusArgument &argument, const QList<IconPixmap> &pixmaps)
{
  argument.beginArray(qMetaTypeId<IconPixmap>());
  for (const IconPixmap &pix : pixmaps)
    argument << pix;
  argument.endArray();
  return argument;
}

const QDBusArgument &operator>>(const QDBusArgument &argument, QList<IconPixmap> &pixmaps)
{
  argument.beginArray();
  pixmaps.clear();
  while (!argument.atEnd()) {
    IconPixmap pix;
    argument >> pix;
    pixmaps.append(pix);
  }
  argument.endArray();
  return argument;
}

QDBusArgument &operator<<(QDBusArgument &argument, const ToolTip &tip)
{
  argument.beginStructure();
  argument << tip.mainText;
  argument << tip.icon;
  argument << tip.title;
  argument << tip.description;
  argument.endStructure();
  return argument;
}

const QDBusArgument &operator>>(const QDBusArgument &argument, ToolTip &tip)
{
  argument.beginStructure();
  argument >> tip.mainText;
  argument >> tip.icon;
  argument >> tip.title;
  argument >> tip.description;
  argument.endStructure();
  return argument;
}

SniTrayIconAdaptor::SniTrayIconAdaptor(SniTrayIcon *parent) : QDBusAbstractAdaptor(parent), m_item(parent)
{
}

QString SniTrayIconAdaptor::category() const
{
  return m_item->category();
}

QString SniTrayIconAdaptor::id() const
{
  return m_item->id();
}

QString SniTrayIconAdaptor::title() const
{
  return m_item->title();
}

QString SniTrayIconAdaptor::status() const
{
  return m_item->status();
}

int SniTrayIconAdaptor::windowId() const
{
  return m_item->windowId();
}

QString SniTrayIconAdaptor::iconName() const
{
  return m_item->iconName();
}

QList<IconPixmap> SniTrayIconAdaptor::iconPixmap() const
{
  return m_item->iconPixmap();
}

QString SniTrayIconAdaptor::iconThemePath() const
{
  return m_item->iconThemePath();
}

QString SniTrayIconAdaptor::overlayIconName() const
{
  return m_item->overlayIconName();
}

QList<IconPixmap> SniTrayIconAdaptor::overlayIconPixmap() const
{
  return m_item->overlayIconPixmap();
}

QString SniTrayIconAdaptor::attentionIconName() const
{
  return m_item->attentionIconName();
}

QList<IconPixmap> SniTrayIconAdaptor::attentionIconPixmap() const
{
  return m_item->attentionIconPixmap();
}

QString SniTrayIconAdaptor::attentionMovieName() const
{
  return m_item->attentionMovieName();
}

ToolTip SniTrayIconAdaptor::toolTip() const
{
  return m_item->toolTip();
}

bool SniTrayIconAdaptor::itemIsMenu() const
{
  return m_item->itemIsMenu();
}

QDBusObjectPath SniTrayIconAdaptor::menu() const
{
  return m_item->menu();
}

void SniTrayIconAdaptor::ContextMenu(int x, int y)
{
  m_item->contextMenu(x, y);
}

void SniTrayIconAdaptor::SecondaryActivate(int x, int y)
{
  m_item->secondaryActivate(x, y);
}

void SniTrayIconAdaptor::Scroll(int delta, const QString &orientation)
{
  m_item->scroll(delta, orientation);
}

void SniTrayIconAdaptor::ProvideXdgActivationToken(const QString &token)
{
  m_item->provideXdgActivationToken(token);
}

SniTrayIcon::SniTrayIcon(QObject *parent) : QObject(parent)
{
  // The XML types must be known before QtDBus builds introspection for the object.
  qDBusRegisterMetaType<IconPixmap>();
  qDBusRegisterMetaType<QList<IconPixmap>>();
  qDBusRegisterMetaType<ToolTip>();

  m_serviceName = QStringLiteral("org.kde.StatusNotifierItem-%1-1").arg(QCoreApplication::applicationPid());
  m_adaptor = new SniTrayIconAdaptor(this);

  connect(this, &SniTrayIcon::newTitle, m_adaptor, &SniTrayIconAdaptor::NewTitle);
  connect(this, &SniTrayIcon::newIcon, m_adaptor, &SniTrayIconAdaptor::NewIcon);
  connect(this, &SniTrayIcon::newAttentionIcon, m_adaptor, &SniTrayIconAdaptor::NewAttentionIcon);
  connect(this, &SniTrayIcon::newOverlayIcon, m_adaptor, &SniTrayIconAdaptor::NewOverlayIcon);
  connect(this, &SniTrayIcon::newToolTip, m_adaptor, &SniTrayIconAdaptor::NewToolTip);
  connect(this, &SniTrayIcon::newStatus, m_adaptor, &SniTrayIconAdaptor::NewStatus);

  QDBusConnection bus = QDBusConnection::sessionBus();
  if (!bus.isConnected())
    return; // harmless: TrayIcon falls back to QSystemTrayIcon in this case

  if (!bus.registerService(m_serviceName))
    qWarning() << "Deskflow: could not own D-Bus service" << m_serviceName;
  if (!bus.registerObject(QStringLiteral("/StatusNotifierItem"), this, QDBusConnection::ExportAdaptors))
    qWarning() << "Deskflow: could not register /StatusNotifierItem";

  // Registration with the watcher waits for show(): by then the menu and the icon are set,
  // so the shell never reads an item without /MenuBar (Qt's own tray does the same).
}

SniTrayIcon::~SniTrayIcon()
{
  unregister();
}

void SniTrayIcon::show()
{
  if (m_serviceWatcher != nullptr)
    return; // already published
  QDBusConnection bus = QDBusConnection::sessionBus();
  if (!bus.isConnected())
    return;
  registerWithWatcher(); // the watcher may already be up

  m_serviceWatcher = new QDBusServiceWatcher(
      QStringLiteral("org.kde.StatusNotifierWatcher"), bus,
      QDBusServiceWatcher::WatchForRegistration | QDBusServiceWatcher::WatchForOwnerChange, this);
  connect(m_serviceWatcher, &QDBusServiceWatcher::serviceRegistered, this, &SniTrayIcon::registerWithWatcher);
  connect(
      m_serviceWatcher, &QDBusServiceWatcher::serviceOwnerChanged, this,
      [this](const QString &, const QString &, const QString &newOwner) {
        if (!newOwner.isEmpty())
          registerWithWatcher(); // shell restarted / extension re-enabled
      }
  );
}

void SniTrayIcon::unregister()
{
  QDBusConnection bus = QDBusConnection::sessionBus();
  if (!bus.isConnected())
    return;
  bus.unregisterObject(QStringLiteral("/MenuBar"));
  bus.unregisterObject(QStringLiteral("/StatusNotifierItem"));
  bus.unregisterService(m_serviceName);
}

void SniTrayIcon::registerWithWatcher()
{
  QDBusConnection bus = QDBusConnection::sessionBus();
  if (!bus.isConnected())
    return;
  QDBusMessage message = QDBusMessage::createMethodCall(
      QStringLiteral("org.kde.StatusNotifierWatcher"), QStringLiteral("/StatusNotifierWatcher"),
      QStringLiteral("org.kde.StatusNotifierWatcher"), QStringLiteral("RegisterStatusNotifierItem"));
  message << m_serviceName;
  bus.asyncCall(message); // no watcher (e.g. private test bus) is fine
}

void SniTrayIcon::setIcon(const QIcon &icon)
{
  m_icon = icon;
  m_iconName = icon.name();
  m_iconPixmaps = pixmapsFromIcon(icon);
  Q_EMIT newIcon();
}

void SniTrayIcon::setContextMenu(QMenu *menu)
{
  m_menu = menu;
  QDBusConnection bus = QDBusConnection::sessionBus();
  if (!bus.isConnected())
    return;

  if (m_exporter != nullptr) {
    bus.unregisterObject(QStringLiteral("/MenuBar"));
    delete m_menuObject; // also deletes the exporter (its child)
    m_menuObject = nullptr;
    m_exporter = nullptr;
  }

  if (menu != nullptr) {
    m_menuObject = new QObject(this);
    m_exporter = new DBusMenuExporter(menu, m_menuObject);
    if (!bus.registerObject(QStringLiteral("/MenuBar"), m_menuObject, QDBusConnection::ExportAdaptors))
      qWarning() << "Deskflow: could not register /MenuBar";
  }
}

QString SniTrayIcon::category() const
{
  return QStringLiteral("ApplicationStatus");
}

QString SniTrayIcon::id() const
{
  return QStringLiteral("Deskflow");
}

QString SniTrayIcon::title() const
{
  return QStringLiteral("Deskflow");
}

QString SniTrayIcon::status() const
{
  return QStringLiteral("Active");
}

int SniTrayIcon::windowId() const
{
  return 0;
}

QString SniTrayIcon::iconName() const
{
  return m_iconName;
}

QList<IconPixmap> SniTrayIcon::iconPixmap() const
{
  return m_iconPixmaps;
}

QString SniTrayIcon::iconThemePath() const
{
  return {};
}

QString SniTrayIcon::overlayIconName() const
{
  return {};
}

QList<IconPixmap> SniTrayIcon::overlayIconPixmap() const
{
  return {};
}

QString SniTrayIcon::attentionIconName() const
{
  return {};
}

QList<IconPixmap> SniTrayIcon::attentionIconPixmap() const
{
  return {};
}

QString SniTrayIcon::attentionMovieName() const
{
  return {};
}

ToolTip SniTrayIcon::toolTip() const
{
  ToolTip tip;
  tip.title = QStringLiteral("Deskflow");
  return tip;
}

bool SniTrayIcon::itemIsMenu() const
{
  return true;
}

QDBusObjectPath SniTrayIcon::menu() const
{
  return QDBusObjectPath(QStringLiteral("/MenuBar"));
}

void SniTrayIcon::contextMenu(int x, int y)
{
  Q_UNUSED(x)
  Q_UNUSED(y)
  // The shell reads our menu over dbusmenu and displays it itself.
}

void SniTrayIcon::secondaryActivate(int x, int y)
{
  Q_UNUSED(x)
  Q_UNUSED(y)
  Q_EMIT activated(QSystemTrayIcon::MiddleClick);
}

void SniTrayIcon::scroll(int delta, const QString &orientation)
{
  Q_UNUSED(delta)
  Q_UNUSED(orientation)
}

void SniTrayIcon::provideXdgActivationToken(const QString &token)
{
  qputenv("XDG_ACTIVATION_TOKEN", token.toUtf8());
}

} // namespace deskflow::gui
