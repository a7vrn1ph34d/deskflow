/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "deskflow/ClipboardSync.h"

#include "base/Log.h"
#include "deskflow/Clipboard.h"
#include "deskflow/ProtocolTypes.h"
#include "deskflow/ProtocolUtil.h"
#include "io/IStream.h"

#include <QByteArrayView>
#include <QCryptographicHash>

#include <algorithm>
#include <cstring>

namespace {

int64_t msSince(std::chrono::steady_clock::time_point t)
{
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t).count();
}

std::string sha256(const std::string &data)
{
  const auto h = QCryptographicHash::hash(QByteArrayView(data.data(), static_cast<qsizetype>(data.size())),
                                          QCryptographicHash::Sha256);
  return std::string(h.constData(), static_cast<size_t>(h.size()));
}

} // namespace

//
// ClipboardItem
//

std::shared_ptr<ClipboardItem> ClipboardItem::make(std::string data, uint32_t flags)
{
  auto item = std::make_shared<ClipboardItem>();
  item->hash = sha256(data);
  item->data = std::move(data);
  item->flags = flags;
  return item;
}

std::shared_ptr<ClipboardItem> ClipboardItem::fromClipboard(const IClipboard &clipboard, uint32_t flags)
{
  return make(IClipboard::marshall(&clipboard), flags);
}

std::string ClipboardItem::describe() const
{
  static const char *const names[] = {"text", "html", "bmp", "png", "jpeg"};
  Clipboard c;
  c.unmarshall(data, 0);
  std::string out;
  c.open(0);
  for (int f = 0; f < static_cast<int>(IClipboard::Format::TotalFormats); ++f) {
    const auto format = static_cast<IClipboard::Format>(f);
    if (!c.has(format))
      continue;
    if (!out.empty())
      out += ", ";
    out += (f < static_cast<int>(std::size(names)) ? names[f] : "?");
    out += " " + std::to_string(c.get(format).size()) + " B";
  }
  c.close();
  if (flags & kTransient)
    out += " [transient]";
  if (flags & kConcealed)
    out += " [concealed]";
  if (flags & kPaste)
    out += " [paste]";
  return out.empty() ? std::string("empty") : out;
}

//
// ClipboardSync
//

ClipboardSync::ClipboardSync(deskflow::IStream *stream, std::string peerName)
    : m_stream(stream),
      m_peer(std::move(peerName))
{
}

bool ClipboardSync::isV2Message(const uint8_t *code)
{
  return memcmp(code, kMsgDClipboardOffer, 4) == 0 || memcmp(code, kMsgDClipboardChunk, 4) == 0 ||
         memcmp(code, kMsgDClipboardAck, 4) == 0 || memcmp(code, kMsgDClipboardCancel, 4) == 0;
}

void ClipboardSync::send(ClipboardItemPtr item, bool urgent)
{
  if (!item)
    return;

  if (item->hash == m_lastHash) {
    LOG_DEBUG("clipboard item unchanged, not sending to \"%s\"", m_peer.c_str());
    return;
  }
  if (m_maxBytes != 0 && item->data.size() > m_maxBytes) {
    LOG_WARN("clipboard item of %zu B exceeds the %zu B limit, not sending", item->data.size(), m_maxBytes);
    return;
  }

  if (m_out) {
    LOG_INFO("diag: clipboard #%u to \"%s\" replaced after %u/%zu B", m_outSeq, m_peer.c_str(), m_outAcked,
             m_out->data.size());
    ProtocolUtil::writef(m_stream, kMsgDClipboardCancel, m_outSeq);
    m_out.reset();
  }

  m_out = std::move(item);
  m_lastHash = m_out->hash;
  ++m_outSeq;
  m_outSent = 0;
  m_outAcked = 0;
  m_outUrgent = urgent;
  m_outStart = std::chrono::steady_clock::now();

  LOG_INFO("diag: clipboard #%u to \"%s\": %s%s", m_outSeq, m_peer.c_str(), m_out->describe().c_str(),
           urgent ? " (urgent)" : "");
  ProtocolUtil::writef(m_stream, kMsgDClipboardOffer, m_outSeq, m_out->flags, static_cast<uint32_t>(m_out->data.size()),
                       &m_out->hash);
  if (m_out->data.empty()) {
    m_out.reset();
    return;
  }
  pump();
}

void ClipboardSync::pump()
{
  if (!m_out)
    return;

  const auto size = static_cast<uint32_t>(m_out->data.size());
  while (m_outSent < size) {
    if (!m_outUrgent && m_outSent - m_outAcked >= kWindowBytes)
      break;
    const uint32_t n = std::min(kChunkBytes, size - m_outSent);
    ProtocolUtil::writef(m_stream, kMsgDClipboardChunk, m_outSeq, n,
                         reinterpret_cast<const uint8_t *>(m_out->data.data() + m_outSent));
    m_outSent += n;
  }
}

bool ClipboardSync::handleMessage(const uint8_t *code)
{
  if (memcmp(code, kMsgDClipboardOffer, 4) == 0) {
    recvOffer();
  } else if (memcmp(code, kMsgDClipboardChunk, 4) == 0) {
    recvChunk();
  } else if (memcmp(code, kMsgDClipboardAck, 4) == 0) {
    recvAck();
  } else if (memcmp(code, kMsgDClipboardCancel, 4) == 0) {
    recvCancel();
  } else {
    return false;
  }
  return true;
}

void ClipboardSync::recvOffer()
{
  uint32_t seq = 0;
  uint32_t flags = 0;
  uint32_t size = 0;
  std::string hash;
  if (!ProtocolUtil::readf(m_stream, kMsgDClipboardOffer + 4, &seq, &flags, &size, &hash)) {
    LOG_ERR("invalid clipboard offer from \"%s\"", m_peer.c_str());
    return;
  }

  if (m_inActive) {
    LOG_INFO("diag: clipboard #%u from \"%s\" abandoned for #%u", m_inSeq, m_peer.c_str(), seq);
  }

  m_inSeq = seq;
  m_inFlags = flags;
  m_inSize = size;
  m_inHash = std::move(hash);
  m_inData.clear();
  m_inReceived = 0;
  m_inStart = std::chrono::steady_clock::now();
  m_inDiscard = (m_maxBytes != 0 && size > m_maxBytes);
  m_inActive = true;
  if (m_inDiscard) {
    LOG_WARN("clipboard item of %u B from \"%s\" exceeds the %zu B limit, ignoring it", size, m_peer.c_str(),
             m_maxBytes);
  } else {
    m_inData.reserve(size);
  }

  if (size == 0) {
    // nothing follows; an empty clipboard
    recvChunk();
  }
}

void ClipboardSync::recvChunk()
{
  uint32_t seq = m_inSeq;
  std::string data;
  // an empty item finishes without a chunk message (see recvOffer)
  const bool empty = m_inActive && m_inSize == 0;
  if (!empty && !ProtocolUtil::readf(m_stream, kMsgDClipboardChunkRead + 4, &seq, &data)) {
    LOG_ERR("invalid clipboard chunk from \"%s\"", m_peer.c_str());
    return;
  }

  if (!m_inActive || seq != m_inSeq) {
    // left over from a cancelled item
    return;
  }

  if (m_inReceived + data.size() > m_inSize) {
    LOG_ERR("clipboard #%u from \"%s\" is larger than announced, dropping it", seq, m_peer.c_str());
    m_inActive = false;
    m_inData.clear();
    return;
  }
  m_inReceived += static_cast<uint32_t>(data.size());
  if (!m_inDiscard) {
    m_inData.append(data);
  }
  if (!empty) {
    // also for a discarded item, so the sender's window keeps moving
    ProtocolUtil::writef(m_stream, kMsgDClipboardAck, seq, m_inReceived);
  }
  if (m_inReceived < m_inSize) {
    return;
  }

  // complete
  m_inActive = false;
  if (m_inDiscard) {
    return;
  }

  auto item = ClipboardItem::make(std::move(m_inData), m_inFlags);
  m_inData.clear();
  if (item->hash != m_inHash) {
    LOG_ERR("clipboard #%u from \"%s\" is corrupt (hash mismatch), dropping it", seq, m_peer.c_str());
    return;
  }

  LOG_INFO("diag: clipboard #%u from \"%s\" received in %lld ms: %s", seq, m_peer.c_str(),
           (long long)msSince(m_inStart), item->describe().c_str());
  m_lastHash = item->hash;
  if (m_onItem) {
    m_onItem(std::move(item));
  }
}

void ClipboardSync::recvAck()
{
  uint32_t seq = 0;
  uint32_t received = 0;
  if (!ProtocolUtil::readf(m_stream, kMsgDClipboardAck + 4, &seq, &received)) {
    LOG_ERR("invalid clipboard ack from \"%s\"", m_peer.c_str());
    return;
  }
  if (!m_out || seq != m_outSeq) {
    return;
  }
  m_outAcked = std::max(m_outAcked, received);
  if (m_outAcked >= m_out->data.size()) {
    LOG_INFO("diag: clipboard #%u to \"%s\" delivered in %lld ms (%zu B)", m_outSeq, m_peer.c_str(),
             (long long)msSince(m_outStart), m_out->data.size());
    m_out.reset();
    return;
  }
  pump();
}

void ClipboardSync::recvCancel()
{
  uint32_t seq = 0;
  if (!ProtocolUtil::readf(m_stream, kMsgDClipboardCancel + 4, &seq)) {
    LOG_ERR("invalid clipboard cancel from \"%s\"", m_peer.c_str());
    return;
  }
  if (m_inActive && seq == m_inSeq) {
    m_inActive = false;
    m_inDiscard = false;
    m_inData.clear();
  }
}
