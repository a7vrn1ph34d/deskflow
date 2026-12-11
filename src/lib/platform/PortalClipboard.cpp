/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "platform/PortalClipboard.h"

#include "base/Log.h"
#include "deskflow/IClipboard.h"

#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

#include <QBuffer>
#include <QByteArrayList>
#include <QImage>

#include <algorithm>

namespace deskflow {

QByteArray PortalClipboard::formatMimeTypes(const char *const *mimeTypes)
{
  if (!mimeTypes || !mimeTypes[0])
    return QByteArrayLiteral("(none)");

  QByteArrayList parts;
  for (int i = 0; mimeTypes[i]; ++i)
    parts.append(mimeTypes[i]);
  return parts.join(", ");
}

namespace {

namespace m = deskflow::mime;

const char *qtFormatFor(std::string_view mime)
{
  if (mime == m::kPng)
    return "PNG";
  if (mime == m::kJpeg)
    return "JPEG";
  if (mime == m::kBmp || mime == "image/bmp")
    return "BMP";
  if (mime == "image/tiff")
    return "TIFF";
  if (mime == "image/webp")
    return "WEBP";
  return nullptr;
}

const PortalClipboard::MimeMap *findMime(const char *selection)
{
  for (const auto &entry : PortalClipboard::kMimes) {
    if (g_strcmp0(selection, entry.selection) == 0)
      return &entry;
  }
  return nullptr;
}

//! The item's image rep, if any
const ClipboardItem::Rep *findImage(const ClipboardItem &item)
{
  for (const auto &rep : item.reps()) {
    if (m::isImage(rep.mime))
      return &rep;
  }
  return nullptr;
}

} // namespace

std::string PortalClipboard::convertImage(std::string_view bytes, std::string_view fromMime, std::string_view toMime)
{
  const char *from = qtFormatFor(fromMime);
  const char *to = qtFormatFor(toMime);
  QImage image;
  if (!from || !to ||
      !image.loadFromData(reinterpret_cast<const uchar *>(bytes.data()), static_cast<int>(bytes.size()), from)) {
    LOG_WARN("failed to decode clipboard %.*s image", static_cast<int>(fromMime.size()), fromMime.data());
    return {};
  }
  QByteArray out;
  QBuffer buf(&out);
  buf.open(QIODevice::WriteOnly);
  if (!image.save(&buf, to)) {
    LOG_WARN("failed to encode clipboard image as %s", to);
    return {};
  }
  return out.toStdString();
}

std::vector<const char *> PortalClipboard::mimesToOffer(const ClipboardItem &item)
{
  const bool anyImage = findImage(item) != nullptr;
  std::vector<const char *> out;
  for (const auto &entry : kMimes) {
    // any image can be served as PNG or JPEG (converted on request)
    if (m::isImage(entry.item) ? anyImage : item.has(entry.item))
      out.push_back(entry.selection);
  }
  if (item.flags() & ClipboardItem::kConcealed)
    out.push_back(kPasswordHintMime);
  return out;
}

QByteArray PortalClipboard::bytesForMime(const ClipboardItem &item, const char *mime)
{
  if (g_strcmp0(mime, kPasswordHintMime) == 0)
    return (item.flags() & ClipboardItem::kConcealed) ? QByteArrayLiteral("secret") : QByteArray();

  const auto *entry = findMime(mime);
  if (!entry)
    return {};
  if (const auto *rep = item.find(entry->item))
    return QByteArray(rep->data.data(), static_cast<qsizetype>(rep->data.size()));
  if (m::isImage(entry->item)) {
    if (const auto *image = findImage(item)) {
      const auto converted = convertImage(image->data, image->mime, entry->item);
      return QByteArray::fromStdString(converted);
    }
  }
  return {};
}

void PortalClipboard::itemToLegacy(const ClipboardItem &item, IClipboard &clipboard)
{
  // the old protocol carries images as a DIB: convert the item's image to BMP
  const auto *image = findImage(item);
  if (!image || image->mime == m::kBmp) {
    item.toLegacy(clipboard);
    return;
  }
  ClipboardItem::Builder builder;
  for (const auto &rep : item.reps()) {
    if (!m::isImage(rep.mime))
      builder.add(rep.mime, rep.data);
  }
  if (auto bmp = convertImage(image->data, image->mime, m::kBmp); !bmp.empty())
    builder.add(m::kBmp, bmp);
  if (auto legacy = builder.build(item.flags()))
    legacy->toLegacy(clipboard);
}

// fork: raw non-blocking fd I/O with one overall deadline. The upstream version
// wrapped the pipe in a buffered QFile (reads could block past poll(), writes
// were only flushed after SelectionWriteDone) and treated a timeout as the end
// of the data, so a slow source produced truncated text or an undecodable image.
static bool setNonBlocking(int fd)
{
  const int flags = fcntl(fd, F_GETFL);
  return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

static qint64 msSince(const std::chrono::steady_clock::time_point &start)
{
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
}

QByteArray PortalClipboard::readSelectionBytes(XdpSession *session, const char *mime, qint64 maxBytes)
{
  const auto start = std::chrono::steady_clock::now();
  const int fd = xdp_session_selection_read(session, mime);
  if (fd < 0) {
    LOG_INFO("diag: portal SelectionRead %s failed (no fd, see libportal warning)", mime);
    return {};
  }
  setNonBlocking(fd);

  QByteArray contents;
  char buf[kChunkBytes];
  bool complete = false;
  const char *failure = nullptr;
  while (true) {
    const qint64 left = kReadTimeoutMs - msSince(start);
    if (left <= 0) {
      failure = "timed out";
      break;
    }
    pollfd pfd{fd, POLLIN, 0};
    const int ready = poll(&pfd, 1, static_cast<int>(left));
    if (ready < 0 && errno == EINTR)
      continue;
    if (ready <= 0) {
      failure = ready == 0 ? "timed out" : "poll failed";
      break;
    }
    const ssize_t n = ::read(fd, buf, sizeof(buf));
    if (n == 0) {
      complete = true;
      break;
    }
    if (n < 0) {
      if (errno == EINTR || errno == EAGAIN)
        continue;
      failure = "read failed";
      break;
    }
    if (contents.size() + n > maxBytes) {
      failure = "larger than the clipboard size limit";
      break;
    }
    contents.append(buf, n);
  }
  ::close(fd);

  if (!complete) {
    LOG_INFO(
        "diag: portal SelectionRead %s %s after %lld bytes, %lld ms; discarded", mime, failure,
        static_cast<long long>(contents.size()), static_cast<long long>(msSince(start))
    );
    return {};
  }
  LOG_INFO(
      "diag: portal SelectionRead %s ok, %lld bytes in %lld ms", mime, static_cast<long long>(contents.size()),
      static_cast<long long>(msSince(start))
  );
  return contents;
}

void PortalClipboard::claimOwnership(const ClipboardItemPtr &item, XdpSession *session)
{
  if (!item || !session)
    return;

  auto mimeTypes = mimesToOffer(*item);
  if (mimeTypes.empty()) {
    LOG_DEBUG("clipboard item has no type the portal can offer, nothing to claim");
    return;
  }
  mimeTypes.push_back(nullptr);

  // libportal sends SetSelection without waiting for the reply; whether it took
  // effect shows up as SelectionOwnerChanged with session_is_owner=true.
  LOG_INFO("diag: portal SetSelection sent, mimes: %s", formatMimeTypes(mimeTypes.data()).constData());
  xdp_session_set_selection(session, mimeTypes.data());
}

void PortalClipboard::serveSelectionTransfer(
    const ClipboardItemPtr &item, XdpSession *session, const char *mime, uint32_t serial
)
{
  const auto start = std::chrono::steady_clock::now();
  bool fdTaken = false;
  auto finish = [&](bool ok, const char *what, qint64 bytes) {
    if (!ok && !fdTaken) {
      // mutter ignores SelectionWriteDone(false) on its own and the pasting
      // program then waits ~15 s (mutter #5199); an fd closed at once ends it.
      if (const int fd = xdp_session_selection_write(session, serial); fd >= 0)
        ::close(fd);
    }
    xdp_session_selection_write_done(session, serial, ok);
    LOG_INFO(
        "diag: portal SelectionTransfer serial %u %s: %s, %lld bytes in %lld ms, SelectionWriteDone(%s)", serial, mime,
        what, static_cast<long long>(bytes), static_cast<long long>(msSince(start)), ok ? "true" : "false"
    );
  };

  if (!item) {
    finish(false, "no clipboard item", 0);
    return;
  }

  const auto data = bytesForMime(*item, mime);
  if (data.isEmpty()) {
    finish(false, "no data for this mime", 0);
    return;
  }

  const int fd = xdp_session_selection_write(session, serial);
  fdTaken = true;
  if (fd < 0) {
    finish(false, "SelectionWrite returned no fd", 0);
    return;
  }
  setNonBlocking(fd);

  const char *buf = data.constData();
  const qint64 total = data.size();
  qint64 written = 0;
  const char *failure = nullptr;
  while (written < total) {
    const qint64 left = kWriteTimeoutMs - msSince(start);
    if (left <= 0) {
      failure = "timed out";
      break;
    }
    pollfd pfd{fd, POLLOUT, 0};
    const int ready = poll(&pfd, 1, static_cast<int>(left));
    if (ready < 0 && errno == EINTR)
      continue;
    if (ready <= 0) {
      failure = ready == 0 ? "timed out" : "poll failed";
      break;
    }
    const ssize_t n = ::write(fd, buf + written, static_cast<size_t>(total - written));
    if (n < 0) {
      if (errno == EINTR || errno == EAGAIN)
        continue;
      failure = "write failed";
      break;
    }
    written += n;
  }
  // close before WriteDone so the reader sees EOF together with the result
  ::close(fd);
  finish(failure == nullptr, failure ? failure : "written", written);
}

ClipboardItemPtr PortalClipboard::readSelectionItem(XdpSession *session, const char *const *mimeTypes, qint64 maxBytes)
{
  if (!session || !mimeTypes || !mimeTypes[0])
    return nullptr;

  // mutter refuses concurrent SelectionRead calls: these run one after
  // another on the glib thread
  uint32_t flags = 0;
  if (g_strv_contains(mimeTypes, kPasswordHintMime)) {
    if (readSelectionBytes(session, kPasswordHintMime, 64).trimmed() == "secret")
      flags |= ClipboardItem::kConcealed;
  }

  std::vector<std::pair<std::string_view, std::string>> reads;
  const auto have = [&reads](std::string_view mime) {
    return std::any_of(reads.begin(), reads.end(), [mime](const auto &r) { return r.first == mime; });
  };
  bool haveImage = false;
  for (const auto &entry : kMimes) {
    const bool isImage = m::isImage(entry.item);
    if (have(entry.item) || (isImage && haveImage) || !g_strv_contains(mimeTypes, entry.selection))
      continue;
    auto bytes = readSelectionBytes(session, entry.selection, maxBytes);
    if (!isImage) {
      while (bytes.endsWith('\0'))
        bytes.chop(1);
      if (entry.item == m::kText)
        bytes.replace("\r\n", "\n");
    }
    if (bytes.isEmpty())
      continue;
    reads.emplace_back(entry.item, bytes.toStdString());
    haveImage = haveImage || isImage;
  }
  if (!haveImage) {
    for (const char *other : kOtherImageMimes) {
      if (!g_strv_contains(mimeTypes, other))
        continue;
      const auto bytes = readSelectionBytes(session, other, maxBytes);
      if (auto png = convertImage(std::string_view(bytes.constData(), bytes.size()), other, m::kPng); !png.empty()) {
        reads.insert(reads.begin(), {m::kPng, std::move(png)});
        break;
      }
    }
  }

  if (reads.empty()) {
    LOG_INFO("diag: portal selection has nothing that is shared: %s", formatMimeTypes(mimeTypes).constData());
    return nullptr;
  }
  ClipboardItem::Builder builder;
  for (const auto &[mime, data] : reads)
    builder.add(mime, data);
  return builder.build(flags);
}

} // namespace deskflow
