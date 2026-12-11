/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "platform/GnomeDesktop.h"

#include "base/IEventQueue.h"
#include "base/Log.h"
#include "base/TMethodJob.h"
#include "mt/Thread.h"
#include "platform/EiComputer.h"
#include "common/Settings.h"
#include "platform/UinputTouchpad.h" // isTestClient
#include "platform/XwaylandClipboard.h"

#ifdef HAVE_LIBPORTAL_CLIPBOARD
#include "platform/PortalClipboard.h"
#endif

#include <gio/gunixfdlist.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <functional>
#include <unistd.h>

namespace deskflow {

namespace {

const char *const kDisplayConfig = "org.gnome.Mutter.DisplayConfig";
const char *const kDisplayConfigPath = "/org/gnome/Mutter/DisplayConfig";
const int kCallTimeoutMs = 5000;

GVariant *callSync(
    GDBusConnection *bus, const char *name, const char *path, const char *iface, const char *method, GVariant *params,
    const char *replyType, GError **error
)
{
  return g_dbus_connection_call_sync(
      bus, name, path, iface, method, params, replyType ? G_VARIANT_TYPE(replyType) : nullptr, G_DBUS_CALL_FLAGS_NONE,
      kCallTimeoutMs, nullptr, error
  );
}

} // namespace

#ifdef HAVE_LIBPORTAL_CLIPBOARD
//! SelectionChannel over Xwayland's CLIPBOARD selection
class XwaylandSelectionChannel : public SelectionChannel
{
public:
  explicit XwaylandSelectionChannel(XwaylandClipboard &clipboard) : m_clipboard{clipboard}
  {
  }
  int read(const char *mime) override
  {
    return m_clipboard.read(mime);
  }
  void set(const char *const *mimeTypes) override
  {
    std::vector<std::string> list;
    for (auto m = mimeTypes; m && *m; ++m)
      list.emplace_back(*m);
    m_clipboard.set(list);
  }
  int write(uint32_t serial) override
  {
    return m_clipboard.write(serial);
  }
  void writeDone(uint32_t serial, bool ok) override
  {
    m_clipboard.writeDone(serial, ok);
  }

private:
  XwaylandClipboard &m_clipboard;
};
#endif

GnomeDesktop::Shape *GnomeDesktop::Shape::alloc(int32_t x, int32_t y, int32_t w, int32_t h)
{
  auto *shape = static_cast<Shape *>(malloc(sizeof(Shape)));
  shape->x = x;
  shape->y = y;
  shape->w = w;
  shape->h = h;
  return shape;
}

GnomeDesktop::GnomeDesktop(EiComputer *computer, IEventQueue *events) : m_computer{computer}, m_events{events}
{
  g_autoptr(GError) error = nullptr;
  m_bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &error);
  if (!m_bus) {
    LOG_ERR("gnome: no session bus: %s", error ? error->message : "?");
  }
  m_context = g_main_context_new();
  m_loop = g_main_loop_new(m_context, true);
  m_thread = new Thread(new TMethodJob<GnomeDesktop>(this, &GnomeDesktop::glibThread));
#ifdef HAVE_LIBPORTAL_CLIPBOARD
  if (!sharesClipboard()) {
    LOG_INFO("clipboard: off (%s)", isTestClient() ? "test client" : "client/shareClipboard is false");
    return;
  }
  m_clipboard = std::make_unique<XwaylandClipboard>(
      [this](const std::vector<std::string> &mimeTypes, bool isOwner) {
        invoke([this, mimeTypes, isOwner] { ownerChanged(mimeTypes, isOwner); });
      },
      [this](const std::string &mime, uint32_t serial) { invoke([this, mime, serial] { transfer(mime, serial); }); }
  );
  LOG_INFO("clipboard: through Xwayland, no remote desktop session");
#endif
}

GnomeDesktop::~GnomeDesktop()
{
  if (m_thread) {
    g_main_loop_quit(m_loop);
    g_main_context_wakeup(m_context);
    m_thread->cancel();
    m_thread->wait();
    delete m_thread;
    m_thread = nullptr;
  }
  if (m_bus && m_monitorsSignal)
    g_dbus_connection_signal_unsubscribe(m_bus, m_monitorsSignal);
  g_main_loop_unref(m_loop);
  g_main_context_unref(m_context);
  if (m_bus)
    g_object_unref(m_bus);
}

bool GnomeDesktop::sharesClipboard()
{
  return !isTestClient() && Settings::value(Settings::Client::ShareClipboard).toBool();
}

bool GnomeDesktop::isUsable()
{
  g_autoptr(GError) error = nullptr;
  g_autoptr(GDBusConnection) bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &error);
  if (!bus)
    return false;
  g_autoptr(GVariant) reply = callSync(
      bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameHasOwner",
      g_variant_new("(s)", kDisplayConfig), "(b)", &error
  );
  gboolean gnome = false;
  if (reply)
    g_variant_get(reply, "(b)", &gnome);
  if (!gnome)
    return false;
#ifdef HAVE_LIBPORTAL_CLIPBOARD
  if (sharesClipboard() && !XwaylandClipboard::isAvailable()) {
    LOG_INFO("gnome: no Xwayland to share the clipboard through; using a remote desktop session");
    return false;
  }
#endif
  return true;
}

void GnomeDesktop::glibThread(const void *)
{
  g_main_context_push_thread_default(m_context);

  // subscriptions and name watches deliver to the thread-default context of
  // the subscribing thread, so set them up here
  if (m_bus) {
    m_monitorsSignal = g_dbus_connection_signal_subscribe(
        m_bus, kDisplayConfig, kDisplayConfig, "MonitorsChanged", kDisplayConfigPath, nullptr, G_DBUS_SIGNAL_FLAGS_NONE,
        [](GDBusConnection *, const char *, const char *, const char *, const char *, GVariant *, gpointer data) {
          static_cast<GnomeDesktop *>(data)->readShape();
        },
        this, nullptr
    );
    readShape();
  }

  while (g_main_loop_is_running(m_loop)) {
    Thread::testCancel();
    g_main_context_iteration(m_context, true);
  }
  g_main_context_pop_thread_default(m_context);
}

void GnomeDesktop::readShape()
{
  g_autoptr(GError) error = nullptr;
  g_autoptr(GVariant) state = callSync(
      m_bus, kDisplayConfig, kDisplayConfigPath, kDisplayConfig, "GetCurrentState", nullptr, nullptr, &error
  );
  if (!state) {
    LOG_WARN("gnome: cannot read the monitor layout: %s", error ? error->message : "?");
    return;
  }
  g_autoptr(GVariant) monitors = g_variant_get_child_value(state, 1);
  g_autoptr(GVariant) logical = g_variant_get_child_value(state, 2);
  g_autoptr(GVariant) props = g_variant_get_child_value(state, 3);
  guint32 layoutMode = 1; // 1 logical (sizes divided by the scale), 2 physical
  g_variant_lookup(props, "layout-mode", "u", &layoutMode);

  // current mode size per connector
  auto modeSize = [&monitors](const char *connector, int32_t &w, int32_t &h) {
    GVariantIter it;
    g_variant_iter_init(&it, monitors);
    while (GVariant *monitor = g_variant_iter_next_value(&it)) {
      g_autoptr(GVariant) m = monitor;
      const char *name = nullptr;
      g_autoptr(GVariant) spec = g_variant_get_child_value(m, 0);
      g_variant_get_child(spec, 0, "&s", &name);
      if (!name || strcmp(name, connector) != 0)
        continue;
      g_autoptr(GVariant) modes = g_variant_get_child_value(m, 1);
      GVariantIter mi;
      g_variant_iter_init(&mi, modes);
      while (GVariant *mode = g_variant_iter_next_value(&mi)) {
        g_autoptr(GVariant) md = mode;
        g_autoptr(GVariant) mprops = g_variant_get_child_value(md, 6);
        gboolean current = false;
        g_variant_lookup(mprops, "is-current", "b", &current);
        if (current) {
          g_variant_get_child(md, 1, "i", &w);
          g_variant_get_child(md, 2, "i", &h);
          return true;
        }
      }
    }
    return false;
  };

  int32_t minX = INT32_MAX;
  int32_t minY = INT32_MAX;
  int32_t maxX = INT32_MIN;
  int32_t maxY = INT32_MIN;
  GVariantIter it;
  g_variant_iter_init(&it, logical);
  while (GVariant *lm = g_variant_iter_next_value(&it)) {
    g_autoptr(GVariant) l = lm;
    gint32 x = 0;
    gint32 y = 0;
    gdouble scale = 1.0;
    guint32 transform = 0;
    g_variant_get_child(l, 0, "i", &x);
    g_variant_get_child(l, 1, "i", &y);
    g_variant_get_child(l, 2, "d", &scale);
    g_variant_get_child(l, 3, "u", &transform);
    g_autoptr(GVariant) specs = g_variant_get_child_value(l, 5);
    if (g_variant_n_children(specs) == 0)
      continue;
    g_autoptr(GVariant) spec = g_variant_get_child_value(specs, 0);
    const char *connector = nullptr;
    g_variant_get_child(spec, 0, "&s", &connector);
    int32_t w = 0;
    int32_t h = 0;
    if (!connector || !modeSize(connector, w, h))
      continue;
    if (transform % 2 == 1) // 90 or 270 degrees, flipped or not
      std::swap(w, h);
    if (layoutMode == 1 && scale > 0) {
      w = static_cast<int32_t>(std::lround(w / scale));
      h = static_cast<int32_t>(std::lround(h / scale));
    }
    minX = std::min(minX, x);
    minY = std::min(minY, y);
    maxX = std::max(maxX, x + w);
    maxY = std::max(maxY, y + h);
  }
  if (minX == INT32_MAX) {
    LOG_WARN("gnome: no active monitor in the layout");
    return;
  }
  LOG_INFO("gnome: desktop %dx%d at %d,%d", maxX - minX, maxY - minY, minX, minY);
  m_events->addEvent(Event(
      EventTypes::DesktopShapeChanged, m_computer->getEventTarget(), Shape::alloc(minX, minY, maxX, maxY)
  ));
}

void GnomeDesktop::invoke(std::function<void()> job) const
{
  auto *copy = new std::function<void()>(std::move(job));
  g_main_context_invoke_full(
      m_context, G_PRIORITY_DEFAULT,
      [](gpointer data) -> gboolean {
        (*static_cast<std::function<void()> *>(data))();
        return G_SOURCE_REMOVE;
      },
      copy, [](gpointer data) { delete static_cast<std::function<void()> *>(data); }
  );
}

void GnomeDesktop::claimClipboard() const
{
  // called on the core (input) thread
  invoke([this] { const_cast<GnomeDesktop *>(this)->claimClipboardNow(); });
}

void GnomeDesktop::claimClipboardNow()
{
#ifdef HAVE_LIBPORTAL_CLIPBOARD
  if (!m_clipboard)
    return;
  XwaylandSelectionChannel channel{*m_clipboard};
  PortalClipboard::claimOwnership(m_computer->clipboardItem(), channel);
#endif
}

void GnomeDesktop::transfer(const std::string &mimeType, uint32_t serial)
{
#ifdef HAVE_LIBPORTAL_CLIPBOARD
  if (!m_clipboard)
    return;
  XwaylandSelectionChannel channel{*m_clipboard};
  PortalClipboard::serveSelectionTransfer(m_computer->clipboardItem(), channel, mimeType.c_str(), serial);
#else
  (void)mimeType;
  (void)serial;
#endif
}

void GnomeDesktop::ownerChanged(const std::vector<std::string> &mimeTypes, bool isOwner)
{
#ifdef HAVE_LIBPORTAL_CLIPBOARD
  if (!m_clipboard)
    return;
  std::vector<const char *> list;
  for (const auto &m : mimeTypes)
    list.push_back(m.c_str());
  list.push_back(nullptr);
  LOG_INFO(
      "diag: SelectionOwnerChanged received, owner: %s, mimes: %s",
      isOwner ? "Deskflow (SetSelection took effect)" : "another program",
      PortalClipboard::formatMimeTypes(list.data()).constData()
  );
  if (isOwner || mimeTypes.empty())
    return;
  XwaylandSelectionChannel channel{*m_clipboard};
  const qint64 maxBytes = static_cast<qint64>(m_computer->maximumClipboardSize()) * 1024;
  if (auto item = PortalClipboard::readSelectionItem(channel, list.data(), maxBytes))
    m_computer->onLocalClipboardItem(std::move(item));
#else
  (void)mimeTypes;
  (void)isOwner;
#endif
}

} // namespace deskflow
