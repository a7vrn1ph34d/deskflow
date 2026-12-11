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
#include "io/StreamFilter.h"
#include "net/IDataSocket.h"
#include "server/Server.h"

#include <cstring>

#include <QUuid>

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
  detachClipboardData(nullptr);
}

bool ClientProxy1_6::parseMessage(const uint8_t *code)
{
  // fork: clipboard v2 (deskflow/ClipboardSync.h)
  if (memcmp(code, kMsgCClipboardV2, 4) == 0) {
    uint16_t version = 0;
    if (!ProtocolUtil::readf(getStream(), kMsgCClipboardV2 + 4, &version)) {
      return false;
    }
    if (m_clipboardAgreed) {
      return true;
    }
    if (version != ClipboardSync::kVersion || !getServer()->supportsClipboardItems()) {
      LOG_INFO(
          "client \"%s\" offers clipboard v%d; staying with the old clipboard protocol (%s)", getName().c_str(), version,
          version != ClipboardSync::kVersion ? "other version" : "this computer cannot read clipboard items"
      );
      return true;
    }
    LOG_INFO(
        "client \"%s\" syncs the clipboard in the background (v%d), waiting for its clipboard data connection",
        getName().c_str(), version
    );
    m_clipboardAgreed = true;
    m_clipboardToken = QUuid::createUuid().toString(QUuid::Id128).toStdString();
    ProtocolUtil::writef(getStream(), kMsgCClipboardV2, ClipboardSync::kVersion);
    ProtocolUtil::writef(getStream(), kMsgCClipboardToken, &m_clipboardToken);
    return true;
  }
  if (ClipboardSync::isV2Message(code)) {
    // clipboard data belongs on the data connection: on this one it can
    // only be an older fork build's, read off and dropped
    return ClipboardSync::skipMessage(getStream(), code);
  }
  return ClientProxy1_5::parseMessage(code);
}

void ClientProxy1_6::sendClipboardItem(ClipboardItemPtr item, bool urgent)
{
  if (!m_clipboardSync || !item) {
    return;
  }
  const std::string hash = item->hash();
  // the item and the keys take different connections: a paste key that
  // overtakes the item waits for it on the client. Not for the item sent as
  // the connection comes up: the client may keep its own.
  const bool fence = (item->flags() & ClipboardItem::kOnConnect) == 0;
  m_clipboardSync->setMaxBytes(getServer()->getMaximumClipboardSizeBytes());
  m_clipboardSync->send(std::move(item), urgent);
  if (fence) {
    ProtocolUtil::writef(getStream(), kMsgDClipboardFence, &hash);
  }
}

bool ClientProxy1_6::attachClipboardData(const std::string &token, deskflow::IStream *stream)
{
  if (!m_clipboardAgreed || token.empty() || token != m_clipboardToken) {
    return false;
  }
  detachClipboardData("replaced by a new one");

  // best effort: clipboard transfers must not take the queue the keys use
  if (auto *filter = dynamic_cast<StreamFilter *>(stream); filter != nullptr) {
    if (auto *socket = dynamic_cast<IDataSocket *>(filter->getStream()); socket != nullptr) {
      socket->setLowLatency(false);
    }
  }

  m_clipboardStream = stream;
  m_clipboardSync = std::make_unique<ClipboardSync>(stream, getName());
  m_clipboardSync->setMaxBytes(getServer()->getMaximumClipboardSizeBytes());
  m_clipboardSync->setItemHandler([this](ClipboardItemPtr item) { getServer()->onClipboardItem(this, item); });

  using enum EventTypes;
  const auto target = stream->getEventTarget();
  m_events->addHandler(StreamInputReady, target, [this](const auto &) { handleClipboardData(); });
  m_events->addHandler(StreamInputShutdown, target, [this](const auto &) { detachClipboardData("closed"); });
  m_events->addHandler(StreamInputFormatError, target, [this](const auto &) { detachClipboardData("bad data"); });
  m_events->addHandler(StreamOutputError, target, [this](const auto &) { detachClipboardData("write failed"); });
  m_events->addHandler(StreamOutputShutdown, target, [this](const auto &) { detachClipboardData("closed"); });

  LOG_INFO("client \"%s\" clipboard data connection is up (best effort)", getName().c_str());
  getServer()->onClipboardV2Client(this);
  if (auto *history = getServer()->clipboardHistory(); history != nullptr) {
    m_historySync = std::make_unique<ClipboardHistorySync>(stream, *history, getName());
    history->addPeer(m_historySync.get());
  }
  if (stream->isReady()) {
    m_events->addEvent(Event(StreamInputReady, target));
  }
  return true;
}

void ClientProxy1_6::handleClipboardData()
{
  uint8_t code[4];
  while (m_clipboardStream != nullptr && m_clipboardStream->getSize() >= 4) {
    if (m_clipboardStream->read(code, 4) != 4) {
      return;
    }
    if (m_historySync && ClipboardHistorySync::isHistoryMessage(code)) {
      if (!m_historySync->handleMessage(code)) {
        detachClipboardData("bad history message");
        return;
      }
      continue;
    }
    if (!m_clipboardSync->handleMessage(code)) {
      LOG_WARN(
          "unexpected message on the clipboard data connection of \"%s\": %c%c%c%c", getName().c_str(), code[0],
          code[1], code[2], code[3]
      );
      detachClipboardData("unexpected message");
      return;
    }
  }
}

void ClientProxy1_6::sendShowClipboardHistory()
{
  ProtocolUtil::writef(getStream(), kMsgDClipboardShowHistory);
}

void ClientProxy1_6::detachClipboardData(const char *why)
{
  if (m_clipboardStream == nullptr) {
    return;
  }
  using enum EventTypes;
  const auto target = m_clipboardStream->getEventTarget();
  m_events->removeHandler(StreamInputReady, target);
  m_events->removeHandler(StreamInputShutdown, target);
  m_events->removeHandler(StreamInputFormatError, target);
  m_events->removeHandler(StreamOutputError, target);
  m_events->removeHandler(StreamOutputShutdown, target);
  if (why != nullptr) {
    LOG_INFO("diag: client \"%s\" clipboard data connection %s", getName().c_str(), why);
    getServer()->onClipboardDataLost(this);
  }
  m_historySync.reset();
  m_clipboardSync.reset();
  m_clipboardStream->close();
  delete m_clipboardStream;
  m_clipboardStream = nullptr;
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
