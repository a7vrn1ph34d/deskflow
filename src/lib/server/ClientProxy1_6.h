/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2015 - 2016 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "deskflow/ClipboardChunk.h"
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
    return m_clipboardSync != nullptr;
  }
  void sendClipboardItem(ClipboardItemPtr item, bool urgent) override;

protected:
  bool parseMessage(const uint8_t *code) override;

private:
  std::unique_ptr<ClipboardSync> m_clipboardSync; // fork: set once v2 is agreed

  IEventQueue *m_events;
  std::string m_clipboardDataCached;
  ClipboardChunkAssemblyState m_clipboardChunkState;
};
