/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

// fork: clipboard v2 -- background clipboard sync that never holds up input.
//
// One ClipboardSync lives on each end of a connection once both ends sent
// kMsgCClipboardV2. A clipboard item (IClipboard::marshall bytes) is announced
// with kMsgDClipboardOffer and streamed in kMsgDClipboardChunk pieces of at most
// kChunkBytes. The sender keeps at most kWindowBytes unacknowledged on the wire
// (the receiver answers every chunk with kMsgDClipboardAck), so a key or mouse
// message written to the same TCP stream waits behind at most that much
// clipboard data. A newer item cancels the one still in flight
// (kMsgDClipboardCancel). See docs/clipboard-design.md in the outer project.

#pragma once

#include "base/Event.h"
#include "deskflow/IClipboard.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace deskflow {
class IStream;
}

//! One clipboard snapshot as it travels between computers
struct ClipboardItem
{
  enum Flags : uint32_t
  {
    kTransient = 1u << 0, //!< org.nspasteboard.TransientType etc.: do not keep in history
    kConcealed = 1u << 1, //!< passwords: do not keep in history
    kPaste = 1u << 2,     //!< sent right before a forwarded paste key (Handy)
  };

  std::string data; //!< IClipboard::marshall bytes
  uint32_t flags = 0;
  std::string hash; //!< SHA-256 of data (raw 32 bytes)

  static std::shared_ptr<ClipboardItem> make(std::string data, uint32_t flags);
  static std::shared_ptr<ClipboardItem> fromClipboard(const IClipboard &clipboard, uint32_t flags);

  //! "text 12 B, png 204800 B" for diagnostics
  std::string describe() const;
};

using ClipboardItemPtr = std::shared_ptr<const ClipboardItem>;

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
  static constexpr uint32_t kWindowBytes = 48 * 1024;
  static constexpr uint16_t kVersion = 1;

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
  std::string m_inHash;
  std::string m_inData;
  std::chrono::steady_clock::time_point m_inStart;
};
