/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

// fork: clipboard history in the core -- the history, its sync with the
// peers over the clipboard data connection, and the GUI's commands.
//
// GUI -> core (IPC, CoreIpcServer):
//   clipCopy=<id>:<mode>     mode 0 copy, 1 copy and paste, 2 paste as plain text
//   clipPasteKey             press the paste shortcut here (Linux: the GUI cannot)
//   clipDelete=<id>  clipPin=<id>:<0|1>  clipTitle=<id>:<base64url UTF-8>
//   clipClear=<0|1>          1 = pinned too
//   clipImportMaccy=<base64url path of Maccy's Storage.sqlite>
// core -> GUI:
//   clipHistoryChanged=<revision>   reload the history (database is read only for the GUI)
//   clipHistoryShow                 show the history popup (hotkey, or the server asked)
//   clipReady=<id>:<mode>           the entry is in this computer's clipboard
//   clipFailed=<id>                 it could not be fetched
//   clipImported=<count>

#pragma once

#include "base/EventTypes.h"
#include "deskflow/ClipboardHistory.h"

#include <QByteArray>
#include <QJsonObject>
#include <QString>

#include <cstdint>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

class ClipboardHub;
class EventQueueTimer;
class IEventQueue;
namespace deskflow {
class IStream;
}

class ClipboardHistoryService;

/*!
History sync on one clipboard data connection (both ends).

  DHSV%s  the sender's ClipboardHistory::seen(), sent when the connection is up
  DHCH%s  one change (ClipboardHistory change message)
  DHRQ%s  "make entry <id> the current clipboard" (the asker lacks its content)
*/
class ClipboardHistorySync
{
public:
  ClipboardHistorySync(deskflow::IStream *stream, ClipboardHistoryService &service, std::string peer);
  ~ClipboardHistorySync();

  static bool isHistoryMessage(const uint8_t *code);
  //! Handles a message whose 4-byte code was already read
  bool handleMessage(const uint8_t *code);

  void sendSeen(const QJsonObject &seen);
  void sendChange(const QByteArray &change);
  void sendRequest(const std::string &id);

  const std::string &peer() const
  {
    return m_peer;
  }

private:
  deskflow::IStream *m_stream;
  ClipboardHistoryService &m_service;
  std::string m_peer;
};

class ClipboardHistoryService
{
public:
  ClipboardHistoryService(IEventQueue *events, ClipboardHub &hub, std::string machineName);
  ~ClipboardHistoryService();

  ClipboardHistoryService(const ClipboardHistoryService &) = delete;
  ClipboardHistoryService &operator=(const ClipboardHistoryService &) = delete;

  ClipboardHistory &history()
  {
    return m_history;
  }

  //! Presses the paste shortcut on this computer (clipPasteKey); unset where
  //! the GUI does it itself (macOS)
  void setPasteKey(std::function<void()> pasteKey)
  {
    m_pasteKey = std::move(pasteKey);
  }

  //! @name peers (clipboard data connections)
  //@{
  void addPeer(ClipboardHistorySync *sync);
  void removePeer(ClipboardHistorySync *sync);
  void onPeerSeen(ClipboardHistorySync *from, const QJsonObject &seen);
  void onPeerChange(ClipboardHistorySync *from, const QByteArray &change);
  void onPeerRequest(const std::string &id);
  //@}

  //! Tells this computer's GUI to show the history popup
  static void showPopup();

  //! From any thread (the IPC server): queue a GUI command for the service
  static void post(const QString &command, const QString &args);

  //! Reads Maccy's database (a copy is taken first); returns entries imported
  int importMaccy(const QString &path);

private:
  void handleCommands();
  void run(const QString &command, const QString &args);
  void copy(const std::string &id, int mode);
  void onItemArrived(const ClipboardItemPtr &item);
  void notifyChanged();
  void cancelPending(bool failed);
  static int64_t nowMs();

  IEventQueue *m_events;
  ClipboardHub &m_hub;
  ClipboardHistory m_history;
  std::set<ClipboardHistorySync *> m_peers;
  std::function<void()> m_pasteKey;

  // entry being fetched from a peer (clipCopy without local content)
  std::string m_pendingId;
  int m_pendingMode = 0;
  EventQueueTimer *m_pendingTimer = nullptr;

  static std::mutex s_mutex;
  static ClipboardHistoryService *s_instance;
  static std::vector<std::pair<QString, QString>> s_queue;
};
