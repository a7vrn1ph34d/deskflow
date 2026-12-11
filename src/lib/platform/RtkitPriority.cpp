/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

// fork: highest CPU scheduling for the mouse and keyboard threads on Linux.
//
// A user program may not raise its own priority, so ask rtkit
// (org.freedesktop.RealtimeKit1 on the system bus, what PipeWire uses):
//  1. MakeThreadHighPriorityWithPID to rtkit's lowest nice (-15 by default);
//  2. MakeThreadRealtimeWithPID to rtkit's highest real-time priority (SCHED_RR).
// rtkit insists on an RLIMIT_RTTIME: a real-time thread that keeps the CPU longer
// than that without sleeping is killed by the kernel. Safety net: the soft limit is
// set below the hard one and SIGXCPU (sent at the soft limit) moves every raised
// thread back to normal scheduling, which keeps the nice -15 of step 1, and the
// event is logged. An input event takes microseconds; only a long stretch of
// clipboard work on the event loop could get near the limit.

#include "platform/RtkitPriority.h"

#include "base/Log.h"
#include "base/ThreadPriority.h"

#include <gio/gio.h>

#include <atomic>
#include <csignal>
#include <mutex>
#include <sched.h>
#include <sys/resource.h>
#include <unistd.h>
#include <vector>

namespace deskflow {

namespace {

constexpr auto kName = "org.freedesktop.RealtimeKit1";
constexpr auto kPath = "/org/freedesktop/RealtimeKit1";

constexpr int kMaxThreads = 16;
std::atomic<long> s_rtThreads[kMaxThreads];
std::atomic<int> s_rtCount{0};
std::atomic<bool> s_demoted{false};

void onXcpu(int)
{
  // async-signal-safe: plain syscalls only
  const struct sched_param normal{};
  const int n = s_rtCount.load();
  for (int i = 0; i < n && i < kMaxThreads; ++i) {
    sched_setscheduler(static_cast<pid_t>(s_rtThreads[i].load()), SCHED_OTHER, &normal);
  }
  s_demoted = true;
}

gint64 property(GDBusConnection *bus, const char *name, gint64 fallback)
{
  GError *error = nullptr;
  GVariant *reply = g_dbus_connection_call_sync(
      bus, kName, kPath, "org.freedesktop.DBus.Properties", "Get", g_variant_new("(ss)", kName, name),
      G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, 2000, nullptr, &error
  );
  if (!reply) {
    g_clear_error(&error);
    return fallback;
  }
  GVariant *inner = nullptr;
  g_variant_get(reply, "(v)", &inner);
  gint64 value = fallback;
  if (g_variant_is_of_type(inner, G_VARIANT_TYPE_INT32)) {
    value = g_variant_get_int32(inner);
  } else if (g_variant_is_of_type(inner, G_VARIANT_TYPE_INT64)) {
    value = g_variant_get_int64(inner);
  }
  g_variant_unref(inner);
  g_variant_unref(reply);
  return value;
}

bool call(GDBusConnection *bus, const char *method, GVariant *args, const char *what)
{
  GError *error = nullptr;
  GVariant *reply = g_dbus_connection_call_sync(
      bus, kName, kPath, kName, method, args, nullptr, G_DBUS_CALL_FLAGS_NONE, 2000, nullptr, &error
  );
  if (!reply) {
    LOG_WARN("rtkit %s for the %s thread failed: %s", method, what, error ? error->message : "?");
    g_clear_error(&error);
    return false;
  }
  g_variant_unref(reply);
  return true;
}

void raise(long tid, const char *what)
{
  GError *error = nullptr;
  GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, nullptr, &error);
  if (!bus) {
    LOG_WARN("no system bus for rtkit: %s", error ? error->message : "?");
    g_clear_error(&error);
    return;
  }
  const auto pid = static_cast<guint64>(getpid());

  const auto nice = static_cast<gint32>(property(bus, "MinNiceLevel", -15));
  const bool niceOk = call(
      bus, "MakeThreadHighPriorityWithPID", g_variant_new("(tti)", pid, static_cast<guint64>(tid), nice), what
  );

  static std::once_flag s_limits;
  std::call_once(s_limits, [bus] {
    const auto maxUsec = static_cast<rlim_t>(property(bus, "RTTimeUSecMax", 200000));
    struct rlimit limit{};
    limit.rlim_max = maxUsec;
    limit.rlim_cur = maxUsec * 3 / 4;
    if (setrlimit(RLIMIT_RTTIME, &limit) != 0) {
      LOG_WARN("could not set RLIMIT_RTTIME");
    }
    struct sigaction action{};
    action.sa_handler = onXcpu;
    sigemptyset(&action.sa_mask);
    sigaction(SIGXCPU, &action, nullptr);
  });

  const auto prio = static_cast<guint32>(property(bus, "MaxRealtimePriority", 20));
  const int slot = s_rtCount.load();
  bool rtOk = false;
  if (slot < kMaxThreads) {
    s_rtThreads[slot] = tid;
    s_rtCount = slot + 1; // listed before it turns real-time, so the safety net covers it
    rtOk = call(
        bus, "MakeThreadRealtimeWithPID", g_variant_new("(ttu)", pid, static_cast<guint64>(tid), prio), what
    );
  }
  g_object_unref(bus);

  if (rtOk) {
    LOG_INFO("diag: %s thread runs with real-time priority %u (falls back to nice %d)", what, prio, nice);
  } else if (niceOk) {
    LOG_INFO("diag: %s thread runs at nice %d (no real-time priority)", what, nice);
  }
}

} // namespace

void installRtkitThreadPriority()
{
  static std::once_flag s_once;
  std::call_once(s_once, [] { threadPriority::setRaiser(raise); });
}

} // namespace deskflow
