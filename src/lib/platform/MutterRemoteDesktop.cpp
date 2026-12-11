/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "platform/MutterRemoteDesktop.h"

#include "base/IEventQueue.h"
#include "base/Log.h"
#include "base/TMethodJob.h"
#include "mt/Thread.h"
#include "platform/EiComputer.h"

#ifdef HAVE_LIBPORTAL_CLIPBOARD
#include "platform/PortalClipboard.h"
#endif

#include <gio/gunixfdlist.h>

#include <algorithm>
#include <cstring>
#include <functional>
#include <unistd.h>

namespace deskflow {

namespace {

const char *const kService = "org.gnome.Mutter.RemoteDesktop";
const char *const kPath = "/org/gnome/Mutter/RemoteDesktop";
const char *const kIface = "org.gnome.Mutter.RemoteDesktop";
const char *const kSessionIface = "org.gnome.Mutter.RemoteDesktop.Session";
const int kCallTimeoutMs = 5000;
// mutter's ConnectToEIS device-types: keyboard 1, pointer 2 (no touchscreen)
const guint32 kDeviceTypes = 1 | 2;
// fallback only: the session is recreated when the lock screen goes away
const unsigned int kLockedFallbackMs = 60000;
// right after unlocking, mutter may still refuse for a moment
const unsigned int kUnlockRetryMs = 300;
const int kUnlockRetries = 10;
const unsigned int kMaxRetryMs = 30000;

GVariant *emptyOptions()
{
  GVariantBuilder builder;
  g_variant_builder_init(&builder, G_VARIANT_TYPE_VARDICT);
  return g_variant_builder_end(&builder);
}

int takeFd(GVariant *reply, GUnixFDList *fds)
{
  if (!reply || !fds)
    return -1;
  gint32 index = -1;
  g_variant_get(reply, "(h)", &index);
  return g_unix_fd_list_get(fds, index, nullptr);
}


} // namespace

#ifdef HAVE_LIBPORTAL_CLIPBOARD
//! SelectionChannel over a mutter remote desktop session (glib thread only)
class MutterSelectionChannel : public SelectionChannel
{
public:
  using Call = std::function<GVariant *(const char *, GVariant *, GUnixFDList **, GError **)>;
  explicit MutterSelectionChannel(Call call) : m_call{std::move(call)}
  {
  }

  int read(const char *mime) override
  {
    return callForFd("SelectionRead", g_variant_new("(s)", mime));
  }

  void set(const char *const *mimeTypes) override
  {
    GVariantBuilder builder;
    g_variant_builder_init(&builder, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&builder, "{sv}", "mime-types", g_variant_new_strv(mimeTypes, -1));
    g_autoptr(GError) error = nullptr;
    g_autoptr(GVariant) reply = m_call("SetSelection", g_variant_new("(a{sv})", &builder), nullptr, &error);
    if (!reply)
      LOG_INFO("diag: mutter SetSelection failed: %s", error ? error->message : "?");
  }

  int write(uint32_t serial) override
  {
    return callForFd("SelectionWrite", g_variant_new("(u)", serial));
  }

  void writeDone(uint32_t serial, bool ok) override
  {
    g_autoptr(GError) error = nullptr;
    g_autoptr(GVariant) reply = m_call("SelectionWriteDone", g_variant_new("(ub)", serial, ok), nullptr, &error);
    if (!reply)
      LOG_INFO("diag: mutter SelectionWriteDone failed: %s", error ? error->message : "?");
  }

private:
  int callForFd(const char *method, GVariant *params)
  {
    GUnixFDList *fds = nullptr;
    g_autoptr(GError) error = nullptr;
    g_autoptr(GVariant) reply = m_call(method, params, &fds, &error);
    const int fd = takeFd(reply, fds);
    if (fds)
      g_object_unref(fds);
    if (fd < 0)
      LOG_INFO("diag: mutter %s returned no fd: %s", method, error ? error->message : "no fd in reply");
    return fd;
  }

  Call m_call;
};
#endif

MutterRemoteDesktop::MutterRemoteDesktop(EiComputer *computer, IEventQueue *events)
    : m_computer{computer},
      m_events{events}
{
  g_autoptr(GError) error = nullptr;
  m_bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &error);
  if (!m_bus) {
    LOG_ERR("remote desktop: no session bus: %s", error ? error->message : "?");
  }
  m_context = g_main_context_new();
  m_loop = g_main_loop_new(m_context, true);
  m_thread = new Thread(new TMethodJob<MutterRemoteDesktop>(this, &MutterRemoteDesktop::glibThread));
}

MutterRemoteDesktop::~MutterRemoteDesktop()
{
  if (m_thread) {
    g_main_loop_quit(m_loop);
    g_main_context_wakeup(m_context);
    m_thread->cancel();
    m_thread->wait();
    delete m_thread;
    m_thread = nullptr;
  }
  // the glib thread is gone: finish on this thread
  closeSession(false);
  if (m_screenSaverSignal && m_bus)
    g_dbus_connection_signal_unsubscribe(m_bus, m_screenSaverSignal);
  if (m_pending) {
    g_source_destroy(m_pending);
    g_source_unref(m_pending);
  }
  g_main_loop_unref(m_loop);
  g_main_context_unref(m_context);
  if (m_bus)
    g_object_unref(m_bus);
}

bool MutterRemoteDesktop::isAvailable()
{
  g_autoptr(GError) error = nullptr;
  g_autoptr(GDBusConnection) bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &error);
  if (!bus)
    return false;
  g_autoptr(GVariant) reply = g_dbus_connection_call_sync(
      bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameHasOwner",
      g_variant_new("(s)", kService), G_VARIANT_TYPE("(b)"), G_DBUS_CALL_FLAGS_NONE, kCallTimeoutMs, nullptr, &error
  );
  gboolean hasOwner = false;
  if (reply)
    g_variant_get(reply, "(b)", &hasOwner);
  return hasOwner;
}

void MutterRemoteDesktop::glibThread(const void *)
{
  g_main_context_push_thread_default(m_context);

  // signal subscriptions are delivered to the thread-default context of the
  // thread that subscribes, so subscribe here
  if (m_bus) {
    m_screenSaverSignal = g_dbus_connection_signal_subscribe(
        m_bus, "org.gnome.ScreenSaver", "org.gnome.ScreenSaver", "ActiveChanged", "/org/gnome/ScreenSaver", nullptr,
        G_DBUS_SIGNAL_FLAGS_NONE,
        [](GDBusConnection *, const char *, const char *, const char *, const char *, GVariant *params, gpointer data) {
          gboolean active = false;
          g_variant_get(params, "(b)", &active);
          static_cast<MutterRemoteDesktop *>(data)->handleScreenSaver(active);
        },
        this, nullptr
    );
    schedule(0);
  }

  while (g_main_loop_is_running(m_loop)) {
    Thread::testCancel();
    g_main_context_iteration(m_context, true);
  }
  g_main_context_pop_thread_default(m_context);
}

void MutterRemoteDesktop::schedule(unsigned int delayMs)
{
  if (m_pending) {
    g_source_destroy(m_pending);
    g_source_unref(m_pending);
  }
  m_pending = delayMs == 0 ? g_idle_source_new() : g_timeout_source_new(delayMs);
  g_source_set_callback(
      m_pending,
      [](gpointer data) -> gboolean {
        auto self = static_cast<MutterRemoteDesktop *>(data);
        g_source_unref(self->m_pending);
        self->m_pending = nullptr;
        self->connectSession();
        return G_SOURCE_REMOVE;
      },
      this, nullptr
  );
  g_source_attach(m_pending, m_context);
}

GVariant *
MutterRemoteDesktop::callSession(const char *method, GVariant *params, GUnixFDList **outFds, GError **error) const
{
  if (m_sessionPath.empty()) {
    if (params)
      g_variant_unref(g_variant_ref_sink(params));
    g_set_error(error, G_IO_ERROR, G_IO_ERROR_CLOSED, "no session");
    return nullptr;
  }
  return g_dbus_connection_call_with_unix_fd_list_sync(
      m_bus, kService, m_sessionPath.c_str(), kSessionIface, method, params, nullptr, G_DBUS_CALL_FLAGS_NONE,
      kCallTimeoutMs, nullptr, outFds, nullptr, error
  );
}

void MutterRemoteDesktop::connectSession()
{
  if (!m_sessionPath.empty())
    return;

  g_autoptr(GError) error = nullptr;
  g_autoptr(GVariant) created = g_dbus_connection_call_sync(
      m_bus, kService, kPath, kIface, "CreateSession", nullptr, G_VARIANT_TYPE("(o)"), G_DBUS_CALL_FLAGS_NONE,
      kCallTimeoutMs, nullptr, &error
  );
  if (!created) {
    const bool inhibited = error && strstr(error->message, "inhibited");
    if (inhibited) {
      if (!m_waitingForUnlock)
        LOG_INFO("remote desktop: the screen is locked, the session is created again once it is unlocked");
      m_waitingForUnlock = true;
      if (m_unlockRetries > 0) {
        --m_unlockRetries;
        schedule(kUnlockRetryMs);
      } else {
        schedule(kLockedFallbackMs);
      }
    } else {
      m_retryMs = std::min(m_retryMs ? m_retryMs * 2 : 1000u, kMaxRetryMs);
      LOG_WARN(
          "remote desktop: CreateSession failed: %s; trying again in %u ms", error ? error->message : "?", m_retryMs
      );
      schedule(m_retryMs);
    }
    return;
  }
  m_waitingForUnlock = false;
  m_unlockRetries = 0;

  const char *path = nullptr;
  g_variant_get(created, "(&o)", &path);
  m_sessionPath = path;

  m_sessionSignals = g_dbus_connection_signal_subscribe(
      m_bus, kService, kSessionIface, nullptr, m_sessionPath.c_str(), nullptr, G_DBUS_SIGNAL_FLAGS_NONE,
      [](GDBusConnection *, const char *, const char *, const char *, const char *signal, GVariant *params,
         gpointer data) { static_cast<MutterRemoteDesktop *>(data)->handleSessionSignal(signal, params); },
      this, nullptr
  );

  // the clipboard is enabled before Start, like xdg-desktop-portal-gnome does
  {
    g_autoptr(GError) clipError = nullptr;
    g_autoptr(GVariant) reply = callSession("EnableClipboard", g_variant_new("(@a{sv})", emptyOptions()), nullptr, &clipError);
    m_clipboardEnabled = reply != nullptr;
    if (!m_clipboardEnabled)
      LOG_WARN("remote desktop: EnableClipboard failed: %s", clipError ? clipError->message : "?");
  }

  {
    g_autoptr(GError) startError = nullptr;
    g_autoptr(GVariant) reply = callSession("Start", nullptr, nullptr, &startError);
    if (!reply) {
      LOG_WARN("remote desktop: Start failed: %s", startError ? startError->message : "?");
      closeSession(false);
      m_retryMs = std::min(m_retryMs ? m_retryMs * 2 : 1000u, kMaxRetryMs);
      schedule(m_retryMs);
      return;
    }
  }

  int fd = -1;
  {
    GVariantBuilder options;
    g_variant_builder_init(&options, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&options, "{sv}", "device-types", g_variant_new_uint32(kDeviceTypes));
    GUnixFDList *fds = nullptr;
    g_autoptr(GError) eisError = nullptr;
    g_autoptr(GVariant) reply = callSession("ConnectToEIS", g_variant_new("(a{sv})", &options), &fds, &eisError);
    fd = takeFd(reply, fds);
    if (fds)
      g_object_unref(fds);
    if (fd < 0) {
      LOG_WARN("remote desktop: ConnectToEIS failed: %s", eisError ? eisError->message : "no fd");
      closeSession(false);
      m_retryMs = std::min(m_retryMs ? m_retryMs * 2 : 1000u, kMaxRetryMs);
      schedule(m_retryMs);
      return;
    }
  }
  m_retryMs = 0;
  ++m_sessions;

  LOG_INFO(
      "remote desktop: mutter session started (%s, no permission dialog), clipboard %s", m_sessionPath.c_str(),
      m_clipboardEnabled ? "enabled" : "off"
  );

  if (m_clipboardEnabled) {
    m_skipInitialSelection = true;
    m_sessionStartedMs = g_get_monotonic_time() / 1000;
    // hand over what the server sent while there was no session
    claimClipboardNow();
  }

  // socket ownership goes to the EiComputer
  m_events->addEvent(Event(EventTypes::EIConnected, m_computer->getEventTarget(), EiComputer::EiConnectInfo::alloc(fd)));
}

void MutterRemoteDesktop::closeSession(bool notify)
{
  if (m_sessionSignals && m_bus) {
    g_dbus_connection_signal_unsubscribe(m_bus, m_sessionSignals);
    m_sessionSignals = 0;
  }
  if (!m_sessionPath.empty()) {
    // harmless if mutter has closed it already
    g_autoptr(GVariant) reply = callSession("Stop", nullptr, nullptr, nullptr);
    m_sessionPath.clear();
  }
  m_clipboardEnabled = false;
  if (notify)
    m_events->addEvent(Event(EventTypes::EISessionClosed, m_computer->getEventTarget()));
}

void MutterRemoteDesktop::handleScreenSaver(bool active)
{
  LOG_DEBUG("remote desktop: screen lock %s", active ? "on" : "off");
  if (!active && m_sessionPath.empty()) {
    m_unlockRetries = kUnlockRetries;
    schedule(0);
  }
}

void MutterRemoteDesktop::handleSessionSignal(const char *signal, GVariant *params)
{
  if (strcmp(signal, "Closed") == 0) {
    LOG_INFO("remote desktop: mutter closed the session (screen locked or compositor restarted)");
    // mutter dropped it: forget the path without calling Stop on it
    if (m_sessionSignals && m_bus) {
      g_dbus_connection_signal_unsubscribe(m_bus, m_sessionSignals);
      m_sessionSignals = 0;
    }
    m_sessionPath.clear();
    closeSession(true);
    schedule(0);
  } else if (strcmp(signal, "SelectionOwnerChanged") == 0) {
    GVariant *options = nullptr;
    g_variant_get(params, "(@a{sv})", &options);
    handleSelectionOwnerChanged(options);
    g_variant_unref(options);
  } else if (strcmp(signal, "SelectionTransfer") == 0) {
    const char *mime = nullptr;
    guint32 serial = 0;
    g_variant_get(params, "(&su)", &mime, &serial);
    handleSelectionTransfer(mime, serial);
  }
}

void MutterRemoteDesktop::claimClipboard() const
{
  // called on the core (input) thread; the session belongs to the glib thread
  auto source = g_idle_source_new();
  g_source_set_callback(
      source,
      [](gpointer data) -> gboolean {
        static_cast<MutterRemoteDesktop *>(data)->claimClipboardNow();
        return G_SOURCE_REMOVE;
      },
      const_cast<MutterRemoteDesktop *>(this), nullptr
  );
  g_source_attach(source, m_context);
  g_source_unref(source);
}

void MutterRemoteDesktop::claimClipboardNow()
{
#ifdef HAVE_LIBPORTAL_CLIPBOARD
  if (m_sessionPath.empty() || !m_clipboardEnabled) {
    LOG_INFO("diag: clipboard not claimed: %s", m_sessionPath.empty() ? "no session (screen locked?)" : "clipboard off");
    return;
  }
  MutterSelectionChannel channel{[this](const char *m, GVariant *p, GUnixFDList **f, GError **e) {
    return callSession(m, p, f, e);
  }};
  PortalClipboard::claimOwnership(m_computer->getClipboardCache(), channel);
#endif
}

void MutterRemoteDesktop::handleSelectionTransfer(const char *mime, uint32_t serial)
{
#ifdef HAVE_LIBPORTAL_CLIPBOARD
  MutterSelectionChannel channel{[this](const char *m, GVariant *p, GUnixFDList **f, GError **e) {
    return callSession(m, p, f, e);
  }};
  PortalClipboard::serveSelectionTransfer(m_computer->getClipboardCache(), channel, mime, serial);
#else
  (void)mime;
  (void)serial;
#endif
}

void MutterRemoteDesktop::handleSelectionOwnerChanged(GVariant *options)
{
#ifdef HAVE_LIBPORTAL_CLIPBOARD
  g_auto(GStrv) mimeTypes = nullptr;
  gboolean isOwner = false;
  // mutter sends "mime-types" as a tuple holding the list, (as); copied, since
  // the variant is freed at the end of this block
  if (g_autoptr(GVariant) value = g_variant_lookup_value(options, "mime-types", nullptr)) {
    if (g_variant_is_of_type(value, G_VARIANT_TYPE("(as)")))
      g_variant_get(value, "(^as)", &mimeTypes);
    else if (g_variant_is_of_type(value, G_VARIANT_TYPE("as")))
      mimeTypes = g_variant_dup_strv(value, nullptr);
  }
  g_variant_lookup(options, "session-is-owner", "b", &isOwner);

  LOG_INFO(
      "diag: SelectionOwnerChanged received, owner: %s, mimes: %s",
      isOwner ? "this session (SetSelection took effect)" : "another program",
      mimeTypes ? PortalClipboard::formatMimeTypes(mimeTypes).constData() : ""
  );
  if (isOwner) {
    m_skipInitialSelection = false;
    return;
  }
  if (m_skipInitialSelection.exchange(false) &&
      g_get_monotonic_time() / 1000 - m_sessionStartedMs < kInitialSelectionWindowMs) {
    LOG_INFO("diag: selection that existed before the session started, not sent to the server");
    return;
  }
  if (!mimeTypes)
    return;

  MutterSelectionChannel channel{[this](const char *m, GVariant *p, GUnixFDList **f, GError **e) {
    return callSession(m, p, f, e);
  }};
  const qint64 maxBytes = static_cast<qint64>(m_computer->maximumClipboardSize()) * 1024;
  if (PortalClipboard::readSelectionIntoCache(m_computer->getClipboardCache(), channel, mimeTypes, maxBytes))
    m_computer->sendClipboardEvent(EventTypes::ClipboardGrabbed, kClipboardClipboard);
#else
  (void)options;
#endif
}

} // namespace deskflow
