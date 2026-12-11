/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2015 - 2016 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "server/ClientProxy1_6.h"

#include "base/Log.h"
#include "deskflow/ClipboardChunk.h"
#include "deskflow/ProtocolTypes.h"
#include "deskflow/ProtocolUtil.h"
#include "deskflow/StreamChunker.h"
#include "io/IStream.h"
#include "server/Server.h"

#include <cstring>

//
// ClientProxy1_6
//

ClientProxy1_6::ClientProxy1_6(const std::string &name, deskflow::IStream *stream, Server *server, IEventQueue *events)
    : ClientProxy1_5(name, stream, server, events),
      m_events(events)
{
  m_events->addHandler(EventTypes::ClipboardSending, this, [this](const auto &e) {
    ClipboardChunk::send(getStream(), e.getDataObject());
  });
}

ClientProxy1_6::~ClientProxy1_6()
{
  m_events->removeHandler(EventTypes::ClipboardSending, this);
}

bool ClientProxy1_6::parseMessage(const uint8_t *code)
{
  // fork: clipboard v2 (deskflow/ClipboardSync.h)
  if (memcmp(code, kMsgCClipboardV2, 4) == 0) {
    uint16_t version = 0;
    if (!ProtocolUtil::readf(getStream(), kMsgCClipboardV2 + 4, &version)) {
      return false;
    }
    if (m_clipboardSync) {
      return true;
    }
    if (version != ClipboardSync::kVersion || !getServer()->supportsClipboardItems()) {
      LOG_INFO(
          "client \"%s\" offers clipboard v%d; staying with the old clipboard protocol (%s)", getName().c_str(), version,
          version != ClipboardSync::kVersion ? "other version" : "this computer cannot read clipboard items"
      );
      return true;
    }
    LOG_INFO("client \"%s\" syncs the clipboard in the background (v%d)", getName().c_str(), version);
    ProtocolUtil::writef(getStream(), kMsgCClipboardV2, ClipboardSync::kVersion);
    m_clipboardSync = std::make_unique<ClipboardSync>(getStream(), getName());
    m_clipboardSync->setMaxBytes(getServer()->getMaximumClipboardSizeBytes());
    m_clipboardSync->setItemHandler([this](ClipboardItemPtr item) { getServer()->onClipboardItem(this, item); });
    getServer()->onClipboardV2Client(this);
    return true;
  }
  if (m_clipboardSync && ClipboardSync::isV2Message(code)) {
    return m_clipboardSync->handleMessage(code);
  }
  if (ClipboardSync::isV2Message(code)) {
    return ClipboardSync::skipMessage(getStream(), code);
  }
  return ClientProxy1_5::parseMessage(code);
}

void ClientProxy1_6::sendClipboardItem(ClipboardItemPtr item, bool urgent)
{
  if (m_clipboardSync) {
    m_clipboardSync->setMaxBytes(getServer()->getMaximumClipboardSizeBytes());
    m_clipboardSync->send(std::move(item), urgent);
  }
}

void ClientProxy1_6::grabClipboard(ClipboardID id)
{
  if (!m_clipboardSync) {
    ClientProxy1_5::grabClipboard(id);
  }
}

void ClientProxy1_6::setClipboardDirty(ClipboardID id, bool dirty)
{
  if (!m_clipboardSync) {
    ClientProxy1_5::setClipboardDirty(id, dirty);
  }
}

void ClientProxy1_6::setClipboard(ClipboardID id, const IClipboard *clipboard)
{
  if (m_clipboardSync) {
    return;
  }
  // ignore if this clipboard is already clean
  if (m_clipboard[id].m_dirty) {
    // this clipboard is now clean
    m_clipboard[id].m_dirty = false;
    Clipboard::copy(&m_clipboard[id].m_clipboard, clipboard);

    std::string data = m_clipboard[id].m_clipboard.marshall();

    size_t size = data.size();
    LOG_INFO("diag: sending clipboard %d to \"%s\" size=%zu", id, getName().c_str(), size);

    StreamChunker::sendClipboard(data, size, id, 0, m_events, this);
  }
}

bool ClientProxy1_6::recvClipboard()
{
  // parse message
  ClipboardID id;
  uint32_t seq;

  auto r = ClipboardChunk::assemble(
      getStream(), m_clipboardDataCached, id, seq, m_clipboardChunkState, m_server->getMaximumClipboardSizeBytes()
  );

  if (r == TransferState::Started) {
    size_t size = ClipboardChunk::getExpectedSize(m_clipboardChunkState);
    LOG_DEBUG("receiving clipboard %d size=%zu", id, size);
  } else if (r == TransferState::Finished) {
    LOG(
        (CLOG_DEBUG "received client \"%s\" clipboard %d seqnum=%d, size=%zu", getName().c_str(), id, seq,
         m_clipboardDataCached.size())
    );
    // save clipboard
    m_clipboard[id].m_clipboard.unmarshall(m_clipboardDataCached, 0);
    m_clipboard[id].m_sequenceNumber = seq;
    m_clipboardDataCached.clear();
    m_clipboardDataCached.shrink_to_fit();

    // notify
    auto *info = new ClipboardInfo;
    info->m_id = id;
    info->m_sequenceNumber = seq;
    m_events->addEvent(Event(EventTypes::ClipboardChanged, getEventTarget(), info));
  } else if (r == TransferState::Error) {
    return false;
  }

  return true;
}
