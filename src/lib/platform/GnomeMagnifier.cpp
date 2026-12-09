/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

// gio before anything that may pull in Qt (Qt defines "signals")
#include <gio/gio.h>

#include "platform/GnomeMagnifier.h"

#include "base/Log.h"

#include <algorithm>
#include <chrono>

namespace deskflow {

namespace {

const char *const kAppsSchema = "org.gnome.desktop.a11y.applications";
const char *const kMagSchema = "org.gnome.desktop.a11y.magnifier";
const double kMinFactor = 1.0;
const double kMaxFactor = 20.0;  // GNOME allows 32; beyond 20 nothing is readable
const double kDefaultFactor = 2.0;

GSettings *open(const char *id)
{
  GSettingsSchemaSource *source = g_settings_schema_source_get_default();
  GSettingsSchema *schema = source ? g_settings_schema_source_lookup(source, id, TRUE) : nullptr;
  if (schema == nullptr) {
    return nullptr;
  }
  g_settings_schema_unref(schema);
  return g_settings_new(id);
}

struct State
{
  bool opened = false;
  GSettings *apps = nullptr;
  GSettings *mag = nullptr;
  bool dragging = false;
  double base = 1.0;
  std::chrono::steady_clock::time_point lastWrite;
};

State &state()
{
  static State s;
  if (!s.opened) {
    s.opened = true;
    s.apps = open(kAppsSchema);
    s.mag = open(kMagSchema);
    if (s.apps == nullptr || s.mag == nullptr) {
      LOG_WARN("screen zoom unavailable: GNOME magnifier settings not found");
    }
  }
  return s;
}

} // namespace

void GnomeMagnifier::toggle()
{
  auto &s = state();
  if (s.apps == nullptr || s.mag == nullptr) {
    return;
  }
  const bool on = g_settings_get_boolean(s.apps, "screen-magnifier-enabled");
  if (!on && g_settings_get_double(s.mag, "mag-factor") < 1.1) {
    g_settings_set_double(s.mag, "mag-factor", kDefaultFactor);
  }
  g_settings_set_boolean(s.apps, "screen-magnifier-enabled", !on);
  g_settings_sync();
  LOG_INFO("screen zoom %s", on ? "off" : "on");
}

void GnomeMagnifier::drag(double ratio, bool end)
{
  auto &s = state();
  if (s.apps == nullptr || s.mag == nullptr) {
    return;
  }
  const bool on = g_settings_get_boolean(s.apps, "screen-magnifier-enabled");
  if (!s.dragging) {
    s.dragging = true;
    s.base = on ? g_settings_get_double(s.mag, "mag-factor") : 1.0;
  }
  // each write is a dconf write (a file write by dconf-service): at most 30/s
  const auto now = std::chrono::steady_clock::now();
  if (!end && now - s.lastWrite < std::chrono::milliseconds(33)) {
    return;
  }
  s.lastWrite = now;
  const double factor = std::clamp(s.base * ratio, kMinFactor, kMaxFactor);
  if (factor > 1.01) {
    g_settings_set_double(s.mag, "mag-factor", factor);
    if (!on) {
      g_settings_set_boolean(s.apps, "screen-magnifier-enabled", true);
    }
  } else if (on) {
    g_settings_set_boolean(s.apps, "screen-magnifier-enabled", false);
  }
  if (end) {
    s.dragging = false;
    g_settings_sync();
    LOG_INFO("screen zoom %.2fx", factor > 1.01 ? factor : 1.0);
  }
}

} // namespace deskflow
