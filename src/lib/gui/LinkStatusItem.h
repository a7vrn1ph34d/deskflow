/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "deskflow/LinkLatency.h"

#include <memory>

namespace deskflow::gui {

//! macOS menu-bar item showing the latency to the slowest connected client.
//! Implemented in Objective-C++ (see LinkStatusItem.mm).
class LinkStatusItem
{
public:
  LinkStatusItem();
  ~LinkStatusItem();

  LinkStatusItem(const LinkStatusItem &) = delete;
  LinkStatusItem &operator=(const LinkStatusItem &) = delete;

  void update(const ::deskflow::LinkStatusLine &status);
  void setNoClients();

private:
  class Impl;
  std::unique_ptr<Impl> m_impl;
};

} // namespace deskflow::gui
