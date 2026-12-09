/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

namespace deskflow {

//! fork: GNOME's screen magnifier (Accessibility > Zoom), driven by the
//! primary's zoom gesture (kMsgDScreenZoom). Writes the GSettings keys
//! org.gnome.desktop.a11y.applications screen-magnifier-enabled and
//! org.gnome.desktop.a11y.magnifier mag-factor; GNOME Shell applies them live.
//! Does nothing if the schemas are missing (not GNOME).
class GnomeMagnifier
{
public:
  //! zoom in to the last zoom factor (2 if none), or zoom out completely
  static void toggle();
  //! ratio since the drag started (> 1 zooms in); end finishes the drag
  static void drag(double ratio, bool end);
};

} // namespace deskflow
