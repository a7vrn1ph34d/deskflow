/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

// fork: clipboard v2 -- background clipboard sync that never holds up input.
//
// One ClipboardSync lives on each end of the clipboard data connection, a
// second connection next to the input one (version 3, see kMsgCClipboardToken). A clipboard item (ClipboardItem::serialize() bytes) is announced
// with kMsgDClipboardOffer and streamed in kMsgDClipboardChunk pieces of at most
// kChunkBytes. The sender keeps at most kWindowBytes unacknowledged on the wire
// (the receiver answers every chunk with kMsgDClipboardAck): that bounds memory
// and how much a newer item waits behind. Version 2 shared the input
// connection, where the window also bounded how long a key waited (48 KB).
// A newer item cancels the one still in flight
// (kMsgDClipboardCancel). See docs/clipboard-design.md in the outer project.

#pragma once

#include "base/Event.h"
#include "deskflow/ClipboardItem.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace deskflow {
class IStream;
}


//! Payload of EventTypes::ClipboardItemReady: a platform computer read a new
//! clipboard item (off the input thread) and hands it to the client/server
class ClipboardItemEventData : public EventData
{
public:
  explicit ClipboardItemEventData(ClipboardItemPtr item) : m_item(std::move(item))
  {
  }
  ClipboardItemPtr m_item;
};

class ClipboardSync
{
public:
  static constexpr uint32_t kChunkBytes = 16 * 1024;
  static constexpr uint32_t kWindowBytes = 256 * 1024;
  //! 2: items are MIME-typed (ClipboardItem). Version 1 (IClipboard::marshall
  //! bytes) was a prototype that never shipped. Both ends use background sync
  //! only when their versions are equal; otherwise they keep the old
  //! clipboard protocol (the payloads differ, the message framing does not).
  // 3: separate data connection, copy time, paste fence; 4: history sync
  // (ClipboardHistorySync) and DCLS
  static constexpr uint16_t kVersion = 4;
  //! Longest a paste key waits for its item (kMsgDClipboardFence)
  static constexpr int kFenceMs = 1000;

  using ItemHandler = std::function<void(ClipboardItemPtr)>;

  ClipboardSync(deskflow::IStream *stream, std::string peerName);

  //! Send \p item; a newer item cancels the one in flight. \p urgent writes
  //! the whole item at once, ignoring the window (small paste-bound items).
  void send(ClipboardItemPtr item, bool urgent = false);

  //! Handle a v2 data message whose 4-byte code was already read. Returns
  //! false if \p code is not one.
  bool handleMessage(const uint8_t *code);

  //! Called with each completely received, verified item
  void setItemHandler(ItemHandler handler)
  {
    m_onItem = std::move(handler);
  }

  //! Largest item accepted from or sent to the peer (0 = no limit)
  void setMaxBytes(size_t bytes)
  {
    m_maxBytes = bytes;
  }

  static bool isV2Message(const uint8_t *code);

  //! Read and drop one background-sync message whose code was already read:
  //! a peer on another version sent it although sync is off here (an older
  //! fork build enables sync whatever version the other end offered).
  //! Returns false if \p code is not one or the message is cut short.
  static bool skipMessage(deskflow::IStream *stream, const uint8_t *code);

private:
  void pump();
  void recvOffer();
  void recvChunk();
  void recvAck();
  void recvCancel();

  deskflow::IStream *m_stream;
  std::string m_peer;
  ItemHandler m_onItem;
  size_t m_maxBytes = 0;
  std::string m_lastHash; // last item sent or received: not sent again

  // outgoing
  ClipboardItemPtr m_out;
  uint32_t m_outSeq = 0;
  uint32_t m_outSent = 0;
  uint32_t m_outAcked = 0;
  bool m_outUrgent = false;
  std::chrono::steady_clock::time_point m_outStart;

  // incoming
  uint32_t m_inSeq = 0;
  bool m_inActive = false;
  bool m_inDiscard = false;
  uint32_t m_inSize = 0;
  uint32_t m_inReceived = 0;
  uint32_t m_inFlags = 0;
  int64_t m_inCopiedAtMs = 0;
  std::string m_inHash;
  std::string m_inData;
  std::chrono::steady_clock::time_point m_inStart;
};
