/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "deskflow/LinkLatency.h"

#include <QString>

#include <cstdint>
#include <memory>
#include <vector>

class QAction;
class QMenu;

namespace deskflow::gui {

//! A custom view for the first tray-menu item: title, current delay and a 2-minute line chart.
//! Implemented in Objective-C++ on macOS; no Objective-C types appear in this header.
class LinkLatencyCard
{
public:
  struct State
  {
    QString title;                   // e.g. "Link latency"; drawn small, grey, uppercase
    QString spanText;                // e.g. "2 min"; under the right end of the chart
    bool hasValue = false;           // false: "—" instead of the number and dot (not connected now)
    int64_t delayMs = 0;
    ::deskflow::LinkLatencyLevel level = ::deskflow::LinkLatencyLevel::Ok;
    QString secondLine;              // e.g. "Last stall 00:19:37 · 0.4 s" / "Disconnected since …"; translated
    QString toolTip;                 // multi-line details; already translated
    QString emptyText;               // non-empty: no chart, this text centred instead (nothing in the window)
    std::vector<::deskflow::LinkLatencyBin> bins; // LinkLatencyHistory::kSeconds entries, oldest first
  };

  //! \p placeholder is an action already in the menu; its NSMenuItem gets the card as its view.
  LinkLatencyCard(QMenu *menu, QAction *placeholder);
  ~LinkLatencyCard();

  LinkLatencyCard(const LinkLatencyCard &) = delete;
  LinkLatencyCard &operator=(const LinkLatencyCard &) = delete;

  void update(const State &state);

private:
  class Impl;
  std::unique_ptr<Impl> m_impl;
};

} // namespace deskflow::gui
