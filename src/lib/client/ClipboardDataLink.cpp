/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "client/ClipboardDataLink.h"

#include "arch/Arch.h"
#include "base/BaseException.h"
#include "base/IEventQueue.h"
#include "base/Log.h"
#include "deskflow/PacketStreamFilter.h"
#include "deskflow/ProtocolTypes.h"
#include "deskflow/ProtocolUtil.h"
#include "net/IDataSocket.h"
#include "net/ISocketFactory.h"
#include "net/SecurityLevel.h"

#include <algorithm>

ClipboardDataLink::ClipboardDataLink(
    IEventQueue *events, ISocketFactory *socketFactory, bool secure, const NetworkAddress &server, std::string token,
    std::string clientName, Callbacks callbacks
)
    : m_events(events),
      m_socketFactory(socketFactory),
      m_secure(secure),
      m_server(server),
      m_token(std::move(token)),
      m_clientName(std::move(clientName)),
      m_callbacks(std::move(callbacks))
{
  connect();
}

ClipboardDataLink::~ClipboardDataLink()
{
  cancelRetry();
  m_historySync.reset();
  m_sync.reset();
  closeStream();
}

void ClipboardDataLink::send(ClipboardItemPtr item, size_t maxBytes)
{
  if (m_sync) {
    m_sync->setMaxBytes(maxBytes);
    m_sync->send(std::move(item), false);
  }
}

void ClipboardDataLink::connect()
{
  cancelRetry();
  const auto level = m_secure ? SecurityLevel::PeerAuth : SecurityLevel::PlainText;
  try {
    IDataSocket *socket = m_socketFactory->create(ARCH->getAddrFamily(m_server.getAddress()), level);
    // clipboard transfers must not share the low-latency queue with the keys
    socket->setLowLatency(false);
    if (m_callbacks.prepareSocket) {
      m_callbacks.prepareSocket(socket);
    }
    m_stream = new PacketStreamFilter(m_events, socket, true);
    m_helloDone = false;

    using enum EventTypes;
    const auto target = m_stream->getEventTarget();
    m_events->addHandler(m_secure ? DataSocketSecureConnected : DataSocketConnected, target, [this](const auto &) {
      handleConnected();
    });
    m_events->addHandler(DataSocketConnectionFailed, target, [this](const auto &e) {
      auto *info = static_cast<IDataSocket::ConnectionFailedInfo *>(e.getData());
      const std::string what = info != nullptr ? info->m_what : std::string("unknown error");
      delete info;
      LOG_INFO("diag: clipboard data connection failed: %s", what.c_str());
      lost(nullptr);
    });
    m_events->addHandler(StreamInputReady, target, [this](const auto &) { handleInput(); });
    m_events->addHandler(StreamInputShutdown, target, [this](const auto &) { lost("closed by the server"); });
    m_events->addHandler(StreamOutputShutdown, target, [this](const auto &) { lost("closed"); });
    m_events->addHandler(StreamOutputError, target, [this](const auto &) { lost("write failed"); });
    m_events->addHandler(StreamInputFormatError, target, [this](const auto &) { lost("bad data"); });

    socket->connect(m_server);
  } catch (BaseException &e) {
    LOG_INFO("diag: clipboard data connection could not start: %s", e.what());
    closeStream();
    scheduleRetry();
  }
}

void ClipboardDataLink::handleConnected()
{
  LOG_DEBUG("clipboard data connection connected, waiting for hello");
}

void ClipboardDataLink::handleInput()
{
  if (m_stream == nullptr) {
    return;
  }
  if (!m_helloDone) {
    handleHello();
    if (!m_helloDone) {
      return;
    }
  }
  uint8_t code[4];
  while (m_stream != nullptr && m_sync && m_stream->getSize() >= 4) {
    if (m_stream->read(code, 4) != 4) {
      return;
    }
    if (m_historySync && ClipboardHistorySync::isHistoryMessage(code)) {
      if (!m_historySync->handleMessage(code)) {
        lost("bad history message");
        return;
      }
      continue;
    }
    if (!m_sync->handleMessage(code)) {
      LOG_WARN("unexpected message on the clipboard data connection: %c%c%c%c", code[0], code[1], code[2], code[3]);
      lost("unexpected message");
      return;
    }
  }
}

void ClipboardDataLink::handleHello()
{
  std::string protocolName;
  int16_t major = 0;
  int16_t minor = 0;
  if (!ProtocolUtil::readf(m_stream, kMsgHello, &protocolName, &major, &minor) || major != kProtocolMajorVersion) {
    lost("unexpected hello");
    return;
  }
  const int16_t helloBackMinor = std::min<int16_t>(minor, kProtocolMinorVersion);
  const std::string name = std::string(kClipboardDataHelloPrefix) + m_token;
  const std::string helloBack = protocolName + kMsgHelloBackArgs;
  ProtocolUtil::writef(m_stream, helloBack.c_str(), kProtocolMajorVersion, helloBackMinor, &name);
  m_helloDone = true;

  m_sync = std::make_unique<ClipboardSync>(m_stream, "server");
  if (m_callbacks.maxBytes) {
    m_sync->setMaxBytes(m_callbacks.maxBytes());
  }
  m_sync->setItemHandler([this](ClipboardItemPtr item) {
    if (m_callbacks.onItem) {
      m_callbacks.onItem(std::move(item));
    }
  });
  m_failures = 0;
  LOG_INFO("clipboard data connection is up (best effort)");
  if (m_callbacks.onUp) {
    m_callbacks.onUp();
  }
  if (m_callbacks.history != nullptr) {
    m_historySync = std::make_unique<ClipboardHistorySync>(m_stream, *m_callbacks.history, "server");
    m_callbacks.history->addPeer(m_historySync.get());
  }
}

void ClipboardDataLink::lost(const char *why)
{
  const bool wasUp = m_sync != nullptr;
  if (why != nullptr) {
    LOG_INFO("diag: clipboard data connection %s, reconnecting in %.0f s", why, kRetrySeconds);
  }
  m_historySync.reset();
  m_sync.reset();
  closeStream();
  if (wasUp && m_callbacks.onDown) {
    m_callbacks.onDown();
  }
  scheduleRetry();
}

void ClipboardDataLink::closeStream()
{
  if (m_stream == nullptr) {
    return;
  }
  using enum EventTypes;
  const auto target = m_stream->getEventTarget();
  for (auto type : {DataSocketConnected, DataSocketSecureConnected, DataSocketConnectionFailed, StreamInputReady,
                    StreamInputShutdown, StreamOutputShutdown, StreamOutputError, StreamInputFormatError}) {
    m_events->removeHandler(type, target);
  }
  delete m_stream;
  m_stream = nullptr;
  m_helloDone = false;
}

void ClipboardDataLink::scheduleRetry()
{
  cancelRetry();
  ++m_failures;
  m_retryTimer = m_events->newOneShotTimer(kRetrySeconds, nullptr);
  m_events->addHandler(EventTypes::Timer, m_retryTimer, [this](const auto &) { connect(); });
}

void ClipboardDataLink::cancelRetry()
{
  if (m_retryTimer != nullptr) {
    m_events->removeHandler(EventTypes::Timer, m_retryTimer);
    m_events->deleteTimer(m_retryTimer);
    m_retryTimer = nullptr;
  }
}
