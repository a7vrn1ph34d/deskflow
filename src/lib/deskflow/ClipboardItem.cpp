/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "deskflow/ClipboardItem.h"

#include "deskflow/IClipboard.h"

#include <QByteArrayView>
#include <QCryptographicHash>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>

namespace deskflow::mime {

bool isText(std::string_view mime)
{
  return mime.starts_with("text/");
}

bool isImage(std::string_view mime)
{
  return mime.starts_with("image/");
}

} // namespace deskflow::mime

namespace {

void putU32(std::string &out, uint32_t v)
{
  const char b[4] = {static_cast<char>(v >> 24), static_cast<char>(v >> 16), static_cast<char>(v >> 8),
                     static_cast<char>(v)};
  out.append(b, 4);
}

bool getU32(std::string_view in, size_t &pos, uint32_t &v)
{
  if (in.size() - pos < 4)
    return false;
  const auto *p = reinterpret_cast<const unsigned char *>(in.data() + pos);
  v = (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
  pos += 4;
  return true;
}

std::string sha256(const std::string &data)
{
  const auto h = QCryptographicHash::hash(
      QByteArrayView(data.data(), static_cast<qsizetype>(data.size())), QCryptographicHash::Sha256
  );
  return std::string(h.constData(), static_cast<size_t>(h.size()));
}

std::string humanBytes(size_t n)
{
  char buf[32];
  if (n >= 1024 * 1024)
    std::snprintf(buf, sizeof(buf), "%.1f MB", n / (1024.0 * 1024.0));
  else
    std::snprintf(buf, sizeof(buf), "%zu B", n);
  return buf;
}

constexpr uint32_t kBmpFileHeaderSize = 14;
constexpr uint32_t kMinDibHeaderSize = 12;

void putLe32(std::string &out, uint32_t v)
{
  const char b[4] = {static_cast<char>(v), static_cast<char>(v >> 8), static_cast<char>(v >> 16),
                     static_cast<char>(v >> 24)};
  out.append(b, 4);
}

} // namespace

//
// ClipboardItem::Builder
//

ClipboardItem::Builder &ClipboardItem::Builder::add(std::string_view mime, std::string_view data)
{
  putU32(m_wire, static_cast<uint32_t>(mime.size()));
  m_wire.append(mime);
  putU32(m_wire, static_cast<uint32_t>(data.size()));
  m_wire.append(data);
  ++m_count;
  return *this;
}

ClipboardItemPtr ClipboardItem::Builder::build(uint32_t flags)
{
  if (m_count == 0)
    return nullptr;
  std::string wire;
  wire.swap(m_wire);
  m_wire.assign(4, '\0');
  const uint32_t count = m_count;
  m_count = 0;
  wire[0] = static_cast<char>(count >> 24);
  wire[1] = static_cast<char>(count >> 16);
  wire[2] = static_cast<char>(count >> 8);
  wire[3] = static_cast<char>(count);
  auto item = parse(std::move(wire), flags);
  if (item) {
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    const_cast<ClipboardItem &>(*item).m_copiedAtMs = std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
  }
  return item;
}

//
// ClipboardItem
//

ClipboardItemPtr ClipboardItem::parse(std::string wire, uint32_t flags)
{
  std::shared_ptr<ClipboardItem> item(new ClipboardItem);
  item->m_wire = std::move(wire);
  item->m_flags = flags;
  if (!item->index())
    return nullptr;
  item->m_hash = sha256(item->m_wire);
  return item;
}

bool ClipboardItem::index()
{
  const std::string_view in(m_wire);
  size_t pos = 0;
  uint32_t count = 0;
  if (!getU32(in, pos, count) || count == 0 || count > 64)
    return false;
  m_reps.reserve(count);
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t mimeLen = 0;
    if (!getU32(in, pos, mimeLen) || mimeLen == 0 || mimeLen > 255 || in.size() - pos < mimeLen)
      return false;
    const auto mime = in.substr(pos, mimeLen);
    pos += mimeLen;
    uint32_t dataLen = 0;
    if (!getU32(in, pos, dataLen) || in.size() - pos < dataLen)
      return false;
    m_reps.push_back({mime, in.substr(pos, dataLen)});
    pos += dataLen;
  }
  return pos == in.size();
}

const ClipboardItem::Rep *ClipboardItem::find(std::string_view mime) const
{
  for (const auto &rep : m_reps) {
    if (rep.mime == mime)
      return &rep;
  }
  return nullptr;
}

ClipboardItemPtr ClipboardItem::withFlags(uint32_t flags) const
{
  std::shared_ptr<ClipboardItem> item(new ClipboardItem);
  item->m_wire = m_wire;
  item->m_flags = flags;
  item->m_copiedAtMs = m_copiedAtMs;
  item->index();
  item->m_hash = m_hash;
  return item;
}

ClipboardItemPtr ClipboardItem::withCopiedAt(int64_t ms) const
{
  auto item = withFlags(m_flags);
  const_cast<ClipboardItem &>(*item).m_copiedAtMs = ms;
  return item;
}

ClipboardItemPtr ClipboardItem::fitWithin(ClipboardItemPtr item, size_t maxBytes, std::string *dropped)
{
  if (!item || maxBytes == 0 || item->size() <= maxBytes)
    return item;

  // drop the largest non-text reps first; text is what is always worth sharing
  std::vector<const Rep *> keep;
  for (const auto &rep : item->reps())
    keep.push_back(&rep);
  std::string droppedText;
  size_t total = item->size();
  while (total > maxBytes) {
    auto largest = keep.end();
    for (auto it = keep.begin(); it != keep.end(); ++it) {
      if (!deskflow::mime::isText((*it)->mime) && (largest == keep.end() || (*it)->data.size() > (*largest)->data.size()))
        largest = it;
    }
    if (largest == keep.end())
      break;
    if (!droppedText.empty())
      droppedText += ", ";
    droppedText += std::string((*largest)->mime) + " " + humanBytes((*largest)->data.size());
    total -= 8 + (*largest)->mime.size() + (*largest)->data.size();
    keep.erase(largest);
  }
  if (dropped)
    *dropped = droppedText.empty() ? std::string("everything") : droppedText;
  if (total > maxBytes || keep.empty())
    return nullptr;

  Builder builder;
  for (const auto *rep : keep)
    builder.add(rep->mime, rep->data);
  auto fitted = builder.build(item->flags());
  return fitted ? fitted->withCopiedAt(item->copiedAtMs()) : nullptr;
}

std::string ClipboardItem::describe() const
{
  std::string out;
  for (const auto &rep : m_reps) {
    if (!out.empty())
      out += ", ";
    out += std::string(rep.mime) + " " + humanBytes(rep.data.size());
  }
  if (m_flags & kTransient)
    out += " [transient]";
  if (m_flags & kConcealed)
    out += " [concealed]";
  if (m_flags & kPaste)
    out += " [paste]";
  if (m_flags & kOnConnect)
    out += " [on connect]";
  return out.empty() ? std::string("empty") : out;
}

ClipboardItemPtr ClipboardItem::fromLegacy(const IClipboard &clipboard, uint32_t flags)
{
  using F = IClipboard::Format;
  Builder builder;
  if (!clipboard.open(0))
    return nullptr;
  std::string bmp;
  if (clipboard.has(F::Bitmap))
    bmp = dibToBmp(clipboard.get(F::Bitmap));
  const std::string html = clipboard.has(F::HTML) ? clipboard.get(F::HTML) : std::string();
  const std::string text = clipboard.has(F::Text) ? clipboard.get(F::Text) : std::string();
  clipboard.close();

  if (!bmp.empty())
    builder.add(deskflow::mime::kBmp, bmp);
  if (!html.empty())
    builder.add(deskflow::mime::kHtml, html);
  if (!text.empty())
    builder.add(deskflow::mime::kText, text);
  return builder.build(flags);
}

void ClipboardItem::toLegacy(IClipboard &clipboard) const
{
  using F = IClipboard::Format;
  clipboard.open(0);
  clipboard.empty();
  if (const auto *text = find(deskflow::mime::kText))
    clipboard.add(F::Text, std::string(text->data));
  if (const auto *html = find(deskflow::mime::kHtml))
    clipboard.add(F::HTML, std::string(html->data));
  if (const auto *bmp = find(deskflow::mime::kBmp)) {
    if (auto dib = bmpToDib(bmp->data); !dib.empty())
      clipboard.add(F::Bitmap, dib);
  }
  clipboard.close();
}

std::string ClipboardItem::dibToBmp(std::string_view dib)
{
  if (dib.size() < 4)
    return {};
  uint32_t headerSize = 0;
  const auto *p = reinterpret_cast<const unsigned char *>(dib.data());
  headerSize = uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
  if (headerSize < kMinDibHeaderSize || headerSize > dib.size())
    return {};

  std::string bmp("BM");
  putLe32(bmp, static_cast<uint32_t>(kBmpFileHeaderSize + dib.size()));
  putLe32(bmp, 0);
  // pixel data follows the DIB header (and the colour table, which the
  // 24/32 bpp BI_RGB bitmaps IClipboard carries do not have)
  putLe32(bmp, kBmpFileHeaderSize + headerSize);
  bmp.append(dib);
  return bmp;
}

std::string ClipboardItem::bmpToDib(std::string_view bmp)
{
  if (bmp.size() <= kBmpFileHeaderSize || bmp.substr(0, 2) != "BM")
    return {};
  return std::string(bmp.substr(kBmpFileHeaderSize));
}
