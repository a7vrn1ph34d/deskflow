/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2015 - 2016 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "deskflow/ClipboardChunk.h"
#include "deskflow/ClipboardHistoryService.h"
#include "deskflow/ClipboardSync.h"
#include "server/ClientProxy1_5.h"

#include <memory>
#include <string>

class Server;
class IEventQueue;

//! Proxy for client implementing protocol version 1.6
class ClientProxy1_6 : public ClientProxy1_5
{
public:
  ClientProxy1_6(const std::string &name, deskflow::IStream *adoptedStream, Server *server, IEventQueue *events);
  ~ClientProxy1_6() override;

  void setClipboard(ClipboardID id, const IClipboard *clipboard) override;
  bool recvClipboard() override;

  // fork (clipboard v2): the old per-switch clipboard messages are not used
  // once the client agreed on v2
  void grabClipboard(ClipboardID) override;
  void setClipboardDirty(ClipboardID, bool) override;
  bool isClipboardV2() const override
  {
    return m_clipboardAgreed;
  }
  void sendClipboardItem(ClipboardItemPtr item, bool urgent) override;

  //! fork (clipboard v3): the connection that answered the hello with this
  //! client's token; carries the clipboard from now on. Takes \p stream.
  //! False if \p token is not this client's.
  bool attachClipboardData(const std::string &token, deskflow::IStream *stream);
  //! fork (clipboard history): the history hotkey was pressed while the
  //! cursor was on this client
  void sendShowClipboardHistory();

protected:
  bool parseMessage(const uint8_t *code) override;

private:
  void handleClipboardData();
  void detachClipboardData(const char *why);

  // fork (clipboard v3): agreed on the input connection; the sync runs on the
  // clipboard data connection while that is up
  bool m_clipboardAgreed = false;
  std::string m_clipboardToken;
  deskflow::IStream *m_clipboardStream = nullptr;
  std::unique_ptr<ClipboardSync> m_clipboardSync;
  std::unique_ptr<ClipboardHistorySync> m_historySync;

  IEventQueue *m_events;
  std::string m_clipboardDataCached;
  ClipboardChunkAssemblyState m_clipboardChunkState;
};
