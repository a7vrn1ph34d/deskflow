/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "deskflow/ClipboardItem.h"
#include "deskflow/ClipboardHistoryService.h"
#include "deskflow/ClipboardSync.h"
#include "net/NetworkAddress.h"

#include <functional>
#include <memory>
#include <string>

class EventQueueTimer;
class IDataSocket;
class IEventQueue;
class ISocketFactory;
namespace deskflow {
class IStream;
}

/*!
fork (clipboard v3): the client's clipboard data connection.

A second connection to the server, made after the server sent its token
(kMsgCClipboardToken) on the input connection. It answers the server's hello
with kClipboardDataHelloPrefix + token, is marked best effort (no DSCP EF),
and from then on carries only the background clipboard sync. If it fails or
drops it reconnects every kRetrySeconds for as long as it exists; the input
connection never carries the clipboard instead.
*/
class ClipboardDataLink
{
public:
  static constexpr double kRetrySeconds = 5.0;

  struct Callbacks
  {
    std::function<void(ClipboardItemPtr)> onItem; //!< an item arrived
    std::function<void()> onUp;                   //!< the sync is running
    std::function<void()> onDown;                 //!< it stopped (reconnecting)
    std::function<size_t()> maxBytes;             //!< largest item accepted
    std::function<void(IDataSocket *)> prepareSocket; //!< e.g. bind to an interface
    ClipboardHistoryService *history = nullptr;       //!< synced while the link is up
  };

  ClipboardDataLink(
      IEventQueue *events, ISocketFactory *socketFactory, bool secure, const NetworkAddress &server,
      std::string token, std::string clientName, Callbacks callbacks
  );
  ~ClipboardDataLink();

  ClipboardDataLink(const ClipboardDataLink &) = delete;
  ClipboardDataLink &operator=(const ClipboardDataLink &) = delete;

  bool isUp() const
  {
    return m_sync != nullptr;
  }
  //! Send \p item to the server (dropped while the link is down)
  void send(ClipboardItemPtr item, size_t maxBytes);

private:
  void connect();
  void handleConnected();
  void handleInput();
  void handleHello();
  void lost(const char *why);
  void closeStream();
  void scheduleRetry();
  void cancelRetry();

  IEventQueue *m_events;
  ISocketFactory *m_socketFactory;
  bool m_secure;
  NetworkAddress m_server;
  std::string m_token;
  std::string m_clientName;
  Callbacks m_callbacks;

  deskflow::IStream *m_stream = nullptr;
  bool m_helloDone = false;
  std::unique_ptr<ClipboardSync> m_sync;
  std::unique_ptr<ClipboardHistorySync> m_historySync;
  EventQueueTimer *m_retryTimer = nullptr;
  int m_failures = 0;
};
