/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

// fork (clipboard v2): the clipboard switchboard of one process.
//
// Every clipboard item passes through here: items copied on this computer
// (onLocalItem) and items received from a peer computer (onPeerItem). The hub
// keeps the current item, drops repeats and echoes (same content hash), cuts
// items down to the size limit, writes peer items to this computer's
// clipboard and forwards every item to the other peers. The server has one hub
// (local = the primary computer, peers = v2 clients); a client has one (local
// = its computer, peer = the server). Clipboard history hooks in as the
// recorder. Runs on the event thread; no locking.

#pragma once

#include "deskflow/ClipboardItem.h"

#include <cstddef>
#include <functional>
#include <map>
#include <string>

class ClipboardHub
{
public:
  using PeerId = const void *;
  using Send = std::function<void(ClipboardItemPtr item, bool urgent)>;
  using Write = std::function<void(ClipboardItemPtr item)>;
  //! \p fromPeer: nullptr for an item copied on this computer
  using Recorder = std::function<void(const ClipboardItemPtr &item, PeerId fromPeer)>;

  explicit ClipboardHub(std::string name) : m_name(std::move(name))
  {
  }

  //! Writes an item into this computer's clipboard
  void setLocalWriter(Write write)
  {
    m_writeLocal = std::move(write);
  }
  //! Every accepted item, for the clipboard history
  void setRecorder(Recorder recorder)
  {
    m_recorder = std::move(recorder);
  }
  //! Largest item shared (0 = no limit); bigger ones lose their non-text reps
  void setMaxBytes(size_t bytes)
  {
    m_maxBytes = bytes;
  }

  void addPeer(PeerId peer, Send send);
  void removePeer(PeerId peer);
  bool hasPeers() const
  {
    return !m_peers.empty();
  }

  //! A new clipboard item copied on this computer
  void onLocalItem(ClipboardItemPtr item);
  //! An item received from \p peer
  void onPeerItem(PeerId peer, ClipboardItemPtr item);
  //! An item chosen from the history: written into this computer's
  //! clipboard, shared, and recorded as a copy made now
  void restore(ClipboardItemPtr item);
  //! Send the current item to \p peer (it just connected), flagged
  //! ClipboardItem::kOnConnect: both ends do this and each keeps whichever
  //! item was copied last, so a copy made while apart is not overwritten
  void sendCurrentTo(PeerId peer);
  //! Which item wins when both were copied in the same millisecond: the
  //! client sets this so both ends settle on the server's
  void setPeerWinsTie(bool peerWins)
  {
    m_peerWinsTie = peerWins;
  }

  ClipboardItemPtr current() const
  {
    return m_current;
  }
  //! Forget the current item (connection lost: copies may go unseen)
  void clearCurrent()
  {
    m_current.reset();
  }

private:
  void accept(PeerId from, ClipboardItemPtr item);

  std::string m_name;
  Write m_writeLocal;
  Recorder m_recorder;
  size_t m_maxBytes = 0;
  std::map<PeerId, Send> m_peers;
  ClipboardItemPtr m_current;
  bool m_peerWinsTie = false;
};
