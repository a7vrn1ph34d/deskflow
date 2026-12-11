/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "deskflow/ClipboardHub.h"

#include <chrono>

#include "base/Log.h"

void ClipboardHub::addPeer(PeerId peer, Send send)
{
  m_peers[peer] = std::move(send);
}

void ClipboardHub::removePeer(PeerId peer)
{
  m_peers.erase(peer);
}

void ClipboardHub::onLocalItem(ClipboardItemPtr item)
{
  accept(nullptr, std::move(item));
}

void ClipboardHub::restore(ClipboardItemPtr item)
{
  if (!item)
    return;
  const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::system_clock::now().time_since_epoch()
  )
                       .count();
  item = item->withFlags(item->flags() & ~(ClipboardItem::kOnConnect | ClipboardItem::kPaste))->withCopiedAt(now);
  const bool same = m_current && m_current->hash() == item->hash();
  // our own write comes back from the system clipboard as an unchanged item
  if (m_writeLocal)
    m_writeLocal(item);
  if (same) {
    m_current = item;
    if (m_recorder)
      m_recorder(item, nullptr); // still a copy: back to the top
    return;
  }
  accept(nullptr, item);
}

void ClipboardHub::onPeerItem(PeerId peer, ClipboardItemPtr item)
{
  if (peer == nullptr)
    return;
  accept(peer, std::move(item));
}

void ClipboardHub::sendCurrentTo(PeerId peer)
{
  if (!m_current)
    return;
  if (auto it = m_peers.find(peer); it != m_peers.end() && it->second)
    it->second(m_current->withFlags(m_current->flags() | ClipboardItem::kOnConnect), false);
}

void ClipboardHub::accept(PeerId from, ClipboardItemPtr item)
{
  if (!item)
    return;

  // fork: a transient copy (org.nspasteboard.TransientType: Handy's dictation
  // paste, a password manager's autotype) is only for this computer: not
  // shared, not recorded, and not the current item, so the original that is
  // put back right after it counts as unchanged
  if (from == nullptr && (item->flags() & ClipboardItem::kTransient)) {
    LOG_INFO("diag: clipboard (%s) from this computer is transient, not shared: %s", m_name.c_str(), item->describe().c_str());
    return;
  }

  const char *source = from == nullptr ? "this computer" : "a peer";
  if (item->flags() & ClipboardItem::kOnConnect) {
    // the peer's current item as the connection came up: keep ours if it
    // was copied later (a copy made here while the two were apart)
    const bool oursIsNewer = m_current && m_current->hash() != item->hash() &&
                             (m_current->copiedAtMs() > item->copiedAtMs() ||
                              (m_current->copiedAtMs() == item->copiedAtMs() && !m_peerWinsTie));
    if (oursIsNewer) {
      LOG_INFO(
          "diag: clipboard (%s) on connect: keeping ours (copied %lld ms later) over the peer's %s", m_name.c_str(),
          static_cast<long long>(m_current->copiedAtMs() - item->copiedAtMs()), item->describe().c_str()
      );
      return;
    }
    item = item->withFlags(item->flags() & ~ClipboardItem::kOnConnect);
  }
  if (m_current && m_current->hash() == item->hash()) {
    // a repeat, or our own write coming back from the system clipboard
    LOG_DEBUG("clipboard (%s) from %s unchanged", m_name.c_str(), source);
    return;
  }

  std::string dropped;
  auto fitted = ClipboardItem::fitWithin(item, m_maxBytes, &dropped);
  if (!fitted) {
    LOG_INFO(
        "diag: clipboard from %s is %zu B, over the %zu B limit even as text, not shared", source, item->size(),
        m_maxBytes
    );
    return;
  }
  if (fitted != item) {
    LOG_INFO("diag: clipboard from %s over the %zu B limit, left out %s", source, m_maxBytes, dropped.c_str());
    if (m_current && m_current->hash() == fitted->hash())
      return;
  }

  m_current = fitted;
  LOG_INFO("diag: clipboard (%s) from %s: %s", m_name.c_str(), source, m_current->describe().c_str());
  if (m_recorder)
    m_recorder(m_current, from);

  if (from != nullptr && m_writeLocal)
    m_writeLocal(m_current);

  const bool urgent = (m_current->flags() & ClipboardItem::kPaste) != 0;
  for (const auto &[peer, send] : m_peers) {
    if (peer != from && send)
      send(m_current, urgent);
  }
}
