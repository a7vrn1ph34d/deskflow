/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

// fork (2026-12-14): how the server tells clients its light/dark appearance
// (kOptionServerAppearance, see OptionTypes.h). It goes over the options
// channel, so no new message and no protocol version: clients that do not
// know the option ignore it.
//   - with the full option list (Server::sendOptions: a client connected, or
//     the configuration was reloaded);
//   - alone when the appearance changes. Not through sendOptions(): that
//     starts with a reset of all options, which restarts the client's
//     heartbeat and relative-mouse state.
// Kept out of Server so the unit tests can check what goes on the wire.

#include "deskflow/OptionTypes.h"
#include "server/BaseClientProxy.h"

namespace deskflow::server {

inline bool isKnownAppearance(uint32_t appearance)
{
  return appearance == kServerAppearanceLight || appearance == kServerAppearanceDark;
}

inline const char *appearanceName(uint32_t appearance)
{
  return appearance == kServerAppearanceLight ? "light" : appearance == kServerAppearanceDark ? "dark" : "unknown";
}

//! Adds the appearance to a full option list, when it is known and shared.
inline void appendAppearanceOption(OptionsList &options, uint32_t appearance, bool share)
{
  if (share && isKnownAppearance(appearance)) {
    options.push_back(kOptionServerAppearance);
    options.push_back(appearance);
  }
}

//! Sends only the appearance to \p client. Returns false when it is unknown (nothing sent).
inline bool sendAppearanceOption(BaseClientProxy &client, uint32_t appearance)
{
  if (!isKnownAppearance(appearance)) {
    return false;
  }
  client.setOptions({kOptionServerAppearance, appearance});
  return true;
}

} // namespace deskflow::server
