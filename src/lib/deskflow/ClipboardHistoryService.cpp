/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "deskflow/ClipboardHistoryService.h"

#include "base/Event.h"
#include "base/IEventQueue.h"
#include "base/Log.h"
#include "common/Settings.h"
#include "deskflow/ClipboardHub.h"
#include "deskflow/ProtocolUtil.h"
#include "deskflow/ipc/CoreIpc.h"
#include "io/IStream.h"

#include <QBuffer>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QJsonDocument>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QUrl>

#include <cstring>

namespace {

const char *const kMsgSeen = "DHSV%s";
const char *const kMsgChange = "DHCH%s";
const char *const kMsgRequest = "DHRQ%s";

//! How long a clipCopy waits for a peer to send an entry's content
constexpr double kFetchSeconds = 10.0;

QString b64url(const QString &s)
{
  return QString::fromLatin1(s.toUtf8().toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
}

QString unb64url(const QString &s)
{
  return QString::fromUtf8(
      QByteArray::fromBase64(s.toLatin1(), QByteArray::Base64UrlEncoding | QByteArray::AbortOnBase64DecodingErrors)
  );
}

std::string normalizeNewlines(const QByteArray &text)
{
  std::string out;
  out.reserve(static_cast<size_t>(text.size()));
  for (qsizetype i = 0; i < text.size(); ++i) {
    if (text[i] == '\r') {
      out += '\n';
      if (i + 1 < text.size() && text[i + 1] == '\n')
        ++i;
    } else {
      out += text[i];
    }
  }
  return out;
}

std::string asPng(const QByteArray &image)
{
  QImage img;
  if (!img.loadFromData(image))
    return {};
  QByteArray png;
  QBuffer buffer(&png);
  buffer.open(QIODevice::WriteOnly);
  img.save(&buffer, "PNG");
  return std::string(png.constData(), static_cast<size_t>(png.size()));
}

} // namespace

//
// ClipboardHistorySync
//

ClipboardHistorySync::ClipboardHistorySync(
    deskflow::IStream *stream, ClipboardHistoryService &service, std::string peer
)
    : m_stream(stream),
      m_service(service),
      m_peer(std::move(peer))
{
}

ClipboardHistorySync::~ClipboardHistorySync()
{
  m_service.removePeer(this);
}

bool ClipboardHistorySync::isHistoryMessage(const uint8_t *code)
{
  return memcmp(code, kMsgSeen, 4) == 0 || memcmp(code, kMsgChange, 4) == 0 || memcmp(code, kMsgRequest, 4) == 0;
}

bool ClipboardHistorySync::handleMessage(const uint8_t *code)
{
  std::string data;
  if (memcmp(code, kMsgSeen, 4) == 0) {
    if (!ProtocolUtil::readf(m_stream, kMsgSeen + 4, &data))
      return false;
    const auto doc = QJsonDocument::fromJson(QByteArray(data.data(), static_cast<qsizetype>(data.size())));
    m_service.onPeerSeen(this, doc.object());
    return true;
  }
  if (memcmp(code, kMsgChange, 4) == 0) {
    if (!ProtocolUtil::readf(m_stream, kMsgChange + 4, &data))
      return false;
    m_service.onPeerChange(this, QByteArray(data.data(), static_cast<qsizetype>(data.size())));
    return true;
  }
  if (memcmp(code, kMsgRequest, 4) == 0) {
    if (!ProtocolUtil::readf(m_stream, kMsgRequest + 4, &data))
      return false;
    m_service.onPeerRequest(data);
    return true;
  }
  return false;
}

void ClipboardHistorySync::sendSeen(const QJsonObject &seen)
{
  const auto json = QJsonDocument(seen).toJson(QJsonDocument::Compact).toStdString();
  ProtocolUtil::writef(m_stream, kMsgSeen, &json);
}

void ClipboardHistorySync::sendChange(const QByteArray &change)
{
  const auto data = change.toStdString();
  ProtocolUtil::writef(m_stream, kMsgChange, &data);
}

void ClipboardHistorySync::sendRequest(const std::string &id)
{
  ProtocolUtil::writef(m_stream, kMsgRequest, &id);
}

//
// ClipboardHistoryService
//

std::mutex ClipboardHistoryService::s_mutex;
ClipboardHistoryService *ClipboardHistoryService::s_instance = nullptr;
std::vector<std::pair<QString, QString>> ClipboardHistoryService::s_queue;

ClipboardHistoryService::ClipboardHistoryService(IEventQueue *events, ClipboardHub &hub, std::string machineName)
    : m_events(events),
      m_hub(hub),
      m_history(std::move(machineName))
{
  m_history.setLimit(Settings::value(Settings::Clipboard::HistorySize).toInt());
  m_history.setIgnorePattern(Settings::value(Settings::Clipboard::IgnorePattern).toString());
  // the client-layer test runs a second core next to the real one: it keeps
  // no history (and must not touch the real one)
  if (qEnvironmentVariable("DESKFLOW_TEST_DEVICES") != QStringLiteral("1"))
    m_history.open(ClipboardHistory::defaultDir());
  m_history.setChangedCallback([this] { notifyChanged(); });
  m_history.setChangeCallback([this](const QByteArray &change) {
    for (auto *peer : m_peers)
      peer->sendChange(change);
  });
  // entries recorded before the pattern was set (they reach the peers as
  // deletions when they connect)
  if (const int removed = m_history.removeIgnored(nowMs()); removed > 0)
    LOG_INFO("clipboard history: removed %d entries matching the ignore pattern", removed);

  m_hub.setRecorder([this](const ClipboardItemPtr &item, ClipboardHub::PeerId from) {
    if (from == nullptr) {
      m_history.recordCopy(item, item->copiedAtMs() != 0 ? item->copiedAtMs() : nowMs());
    } else {
      // the peer records it in its own history and sends the change; keep
      // the content so the entry can be chosen here (unless we ignore it)
      if (!m_history.ignored(ClipboardHistory::titleFor(*item)))
        m_history.storeContent(item);
    }
    onItemArrived(item);
  });

  m_events->addHandler(EventTypes::ClipboardHistoryCommand, this, [this](const auto &) { handleCommands(); });
  {
    std::scoped_lock lock{s_mutex};
    s_instance = this;
    if (!s_queue.empty())
      m_events->addEvent(Event(EventTypes::ClipboardHistoryCommand, this));
  }
  notifyChanged();
}

ClipboardHistoryService::~ClipboardHistoryService()
{
  {
    std::scoped_lock lock{s_mutex};
    if (s_instance == this)
      s_instance = nullptr;
  }
  cancelPending(false);
  m_events->removeHandler(EventTypes::ClipboardHistoryCommand, this);
  m_hub.setRecorder(nullptr);
}

int64_t ClipboardHistoryService::nowMs()
{
  return QDateTime::currentMSecsSinceEpoch();
}

void ClipboardHistoryService::notifyChanged()
{
  ipcSendToClient(QStringLiteral("clipHistoryChanged"), QString::number(m_history.revision()));
}

void ClipboardHistoryService::showPopup()
{
  LOG_INFO("clipboard history: showing the popup here");
  ipcSendToClient(QStringLiteral("clipHistoryShow"));
}

void ClipboardHistoryService::addPeer(ClipboardHistorySync *sync)
{
  m_peers.insert(sync);
  sync->sendSeen(m_history.seen());
}

void ClipboardHistoryService::removePeer(ClipboardHistorySync *sync)
{
  m_peers.erase(sync);
}

void ClipboardHistoryService::onPeerSeen(ClipboardHistorySync *from, const QJsonObject &seen)
{
  const auto changes = m_history.changesSince(seen);
  LOG_INFO("clipboard history: %zu changes for %s", changes.size(), from->peer().c_str());
  for (const auto &change : changes)
    from->sendChange(change);
}

void ClipboardHistoryService::onPeerChange(ClipboardHistorySync *from, const QByteArray &change)
{
  if (!m_history.applyChange(change))
    return;
  // more than one client: pass it on to the others
  for (auto *peer : m_peers) {
    if (peer != from)
      peer->sendChange(change);
  }
}

void ClipboardHistoryService::onPeerRequest(const std::string &id)
{
  if (auto item = m_history.content(id)) {
    LOG_INFO("clipboard history: a peer chose %s, making it the current clipboard", id.substr(0, 12).c_str());
    m_hub.restore(item);
  }
}

void ClipboardHistoryService::post(const QString &command, const QString &args)
{
  std::scoped_lock lock{s_mutex};
  s_queue.emplace_back(command, args);
  if (s_instance != nullptr)
    s_instance->m_events->addEvent(Event(EventTypes::ClipboardHistoryCommand, s_instance));
}

void ClipboardHistoryService::handleCommands()
{
  std::vector<std::pair<QString, QString>> commands;
  {
    std::scoped_lock lock{s_mutex};
    commands.swap(s_queue);
  }
  for (const auto &[command, args] : commands)
    run(command, args);
}

void ClipboardHistoryService::run(const QString &command, const QString &args)
{
  const auto parts = args.split(':');
  const auto id = parts.value(0).toStdString();
  const auto now = nowMs();
  if (command == QStringLiteral("clipCopy")) {
    copy(id, parts.value(1).toInt());
  } else if (command == QStringLiteral("clipPasteKey")) {
    if (m_pasteKey)
      m_pasteKey();
  } else if (command == QStringLiteral("clipDelete")) {
    m_history.remove(id, now);
  } else if (command == QStringLiteral("clipPin")) {
    m_history.setPinned(id, parts.value(1) == QStringLiteral("1"), now);
  } else if (command == QStringLiteral("clipTitle")) {
    m_history.setCustomTitle(id, unb64url(parts.value(1)).toStdString(), now);
  } else if (command == QStringLiteral("clipClear")) {
    const int removed = m_history.clear(args == QStringLiteral("1"), now);
    LOG_INFO("clipboard history: cleared %d entries", removed);
  } else if (command == QStringLiteral("clipImportMaccy")) {
    const int imported = importMaccy(unb64url(args));
    ipcSendToClient(QStringLiteral("clipImported"), QString::number(imported));
  } else {
    LOG_WARN("clipboard history: unknown command %s", qPrintable(command));
  }
}

void ClipboardHistoryService::copy(const std::string &id, int mode)
{
  cancelPending(false);
  auto item = m_history.content(id);
  if (!item) {
    if (m_peers.empty()) {
      LOG_WARN("clipboard history: %s is not here and no peer is connected", id.substr(0, 12).c_str());
      ipcSendToClient(QStringLiteral("clipFailed"), QString::fromStdString(id));
      return;
    }
    // the peer that has it makes it the current clipboard: it arrives here
    // like any copy made there (onItemArrived)
    LOG_INFO("clipboard history: fetching %s from the peers", id.substr(0, 12).c_str());
    m_pendingId = id;
    m_pendingMode = mode;
    for (auto *peer : m_peers)
      peer->sendRequest(id);
    m_pendingTimer = m_events->newOneShotTimer(kFetchSeconds, nullptr);
    m_events->addHandler(EventTypes::Timer, m_pendingTimer, [this](const auto &) {
      LOG_WARN("clipboard history: %s did not arrive", m_pendingId.substr(0, 12).c_str());
      cancelPending(true);
    });
    return;
  }

  if (mode == 2) {
    // plain text: only the text, and only here (transient: not shared or recorded)
    ClipboardItem::Builder builder;
    if (const auto *text = item->find(deskflow::mime::kText))
      builder.add(deskflow::mime::kText, std::string(text->data));
    else if (const auto *uris = item->find("text/uri-list"))
      builder.add("text/uri-list", std::string(uris->data));
    if (auto plain = builder.build(ClipboardItem::kTransient))
      item = plain;
  }
  LOG_INFO("clipboard history: copying %s%s", id.substr(0, 12).c_str(), mode == 2 ? " as plain text" : "");
  m_hub.restore(item);
  ipcSendToClient(QStringLiteral("clipReady"), QStringLiteral("%1:%2").arg(QString::fromStdString(id)).arg(mode));
}

void ClipboardHistoryService::onItemArrived(const ClipboardItemPtr &item)
{
  if (m_pendingId.empty() || !item || ClipboardHistory::hexId(*item) != m_pendingId)
    return;
  const auto id = m_pendingId;
  const int mode = m_pendingMode;
  cancelPending(false);
  if (mode == 2) {
    copy(id, mode); // now here: write the plain text version
    return;
  }
  ipcSendToClient(QStringLiteral("clipReady"), QStringLiteral("%1:%2").arg(QString::fromStdString(id)).arg(mode));
}

void ClipboardHistoryService::cancelPending(bool failed)
{
  if (m_pendingTimer != nullptr) {
    m_events->removeHandler(EventTypes::Timer, m_pendingTimer);
    m_events->deleteTimer(m_pendingTimer);
    m_pendingTimer = nullptr;
  }
  if (failed && !m_pendingId.empty())
    ipcSendToClient(QStringLiteral("clipFailed"), QString::fromStdString(m_pendingId));
  m_pendingId.clear();
}

int ClipboardHistoryService::importMaccy(const QString &path)
{
  // work on a copy: Maccy may be running and writing its database
  QTemporaryDir tmp;
  if (!tmp.isValid())
    return 0;
  const auto copyPath = tmp.filePath(QStringLiteral("Storage.sqlite"));
  for (const auto *suffix : {"", "-wal", "-shm"}) {
    const auto from = path + QString::fromLatin1(suffix);
    if (QFile::exists(from) && !QFile::copy(from, copyPath + QString::fromLatin1(suffix))) {
      LOG_WARN("maccy import: cannot copy %s", qPrintable(from));
      return 0;
    }
  }
  if (!QFile::exists(copyPath)) {
    LOG_WARN("maccy import: %s not found", qPrintable(path));
    return 0;
  }

  // Core Data dates: seconds since 2001-01-01 UTC
  constexpr double kAppleEpoch = 978307200.0;
  const auto toMs = [](double t) { return static_cast<int64_t>((t + kAppleEpoch) * 1000.0); };

  int imported = 0;
  const QString name = QStringLiteral("maccy-import");
  {
    auto db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), name);
    db.setDatabaseName(copyPath);
    if (!db.open()) {
      LOG_WARN("maccy import: cannot open the database");
    } else {
      QSqlQuery items(db);
      items.exec(QStringLiteral(
          "SELECT Z_PK, ZFIRSTCOPIEDAT, ZLASTCOPIEDAT, ZNUMBEROFCOPIES, ZPIN, ZTITLE FROM ZHISTORYITEM"
          " ORDER BY ZLASTCOPIEDAT"
      ));
      while (items.next()) {
        QSqlQuery contents(db);
        contents.prepare(QStringLiteral("SELECT ZTYPE, ZVALUE FROM ZHISTORYITEMCONTENT WHERE ZITEM=? ORDER BY Z_PK"));
        contents.addBindValue(items.value(0));
        contents.exec();
        std::map<QString, QByteArray> byType;
        QStringList files;
        while (contents.next()) {
          const auto type = contents.value(0).toString();
          const auto value = contents.value(1).toByteArray();
          if (type == QStringLiteral("public.file-url"))
            files << QString::fromUtf8(value);
          else if (!byType.contains(type))
            byType[type] = value;
        }
        if (byType.contains(QStringLiteral("org.nspasteboard.ConcealedType")) ||
            byType.contains(QStringLiteral("org.nspasteboard.TransientType")))
          continue;

        // the same reps Deskflow reads from the pasteboard (OSXPasteboardSync)
        ClipboardItem::Builder builder;
        std::string png;
        if (byType.contains(QStringLiteral("public.png")))
          png = std::string(byType[QStringLiteral("public.png")].constData(), byType[QStringLiteral("public.png")].size());
        else if (byType.contains(QStringLiteral("public.tiff")))
          png = asPng(byType[QStringLiteral("public.tiff")]);
        else if (byType.contains(QStringLiteral("public.heic")))
          png = asPng(byType[QStringLiteral("public.heic")]);
        if (!png.empty())
          builder.add(deskflow::mime::kPng, png);
        else if (byType.contains(QStringLiteral("public.jpeg")))
          builder.add(deskflow::mime::kJpeg, byType[QStringLiteral("public.jpeg")].toStdString());
        if (byType.contains(QStringLiteral("public.html")))
          builder.add(deskflow::mime::kHtml, byType[QStringLiteral("public.html")].toStdString());
        if (byType.contains(QStringLiteral("public.rtf")))
          builder.add(deskflow::mime::kRtf, byType[QStringLiteral("public.rtf")].toStdString());
        if (!files.isEmpty()) {
          QStringList uris;
          QStringList paths;
          for (const auto &f : files) {
            uris << f;
            const QUrl url(f);
            paths << (url.isLocalFile() ? url.toLocalFile() : f);
          }
          builder.add("text/uri-list", (uris.join(QStringLiteral("\r\n")) + QStringLiteral("\r\n")).toStdString());
          builder.add(deskflow::mime::kText, paths.join('\n').toStdString());
        } else {
          for (const auto *type : {"public.utf8-plain-text", "public.text", "public.plain-text"}) {
            if (byType.contains(QString::fromLatin1(type))) {
              builder.add(deskflow::mime::kText, normalizeNewlines(byType[QString::fromLatin1(type)]));
              break;
            }
          }
          if (!byType.contains(QStringLiteral("public.utf8-plain-text")) &&
              byType.contains(QStringLiteral("public.utf16-plain-text"))) {
            const auto &u16 = byType[QStringLiteral("public.utf16-plain-text")];
            const auto text = QString::fromUtf16(
                reinterpret_cast<const char16_t *>(u16.constData()), u16.size() / static_cast<qsizetype>(sizeof(char16_t))
            );
            builder.add(deskflow::mime::kText, normalizeNewlines(text.toUtf8()));
          }
        }
        auto item = builder.build(0);
        if (!item)
          continue;
        const bool pinned = !items.value(4).isNull() && !items.value(4).toString().isEmpty();
        // Maccy keeps its generated title too; only a title the user typed
        // differs from ours, and we cannot tell them apart: keep ours
        if (m_history.importEntry(
                item, toMs(items.value(1).toDouble()), toMs(items.value(2).toDouble()),
                std::max(1, items.value(3).toInt()), pinned, std::string()
            ))
          ++imported;
      }
      db.close();
    }
  }
  QSqlDatabase::removeDatabase(name);
  LOG_INFO("maccy import: %d entries from %s", imported, qPrintable(path));
  return imported;
}
