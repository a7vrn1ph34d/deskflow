/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "platform/PortalClipboard.h"

#include "base/Log.h"
#include "platform/EiClipboard.h"

#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

#include <QBuffer>
#include <QByteArrayList>
#include <QDataStream>
#include <QImage>
#include <QList>
#include <QPair>
#include <QSet>
#include <QVarLengthArray>
#include <QtEndian>

namespace deskflow {

static constexpr int kBmpSignatureSize = 2;
static constexpr quint32 kBmpFileHeaderSize = 14;
static constexpr quint32 kMinDibHeaderSize = 12;

QByteArray PortalClipboard::formatMimeTypes(const char *const *mimeTypes)
{
  if (!mimeTypes || !mimeTypes[0])
    return QByteArrayLiteral("(none)");

  QByteArrayList parts;
  for (int i = 0; mimeTypes[i]; ++i)
    parts.append(mimeTypes[i]);
  return parts.join(", ");
}

const PortalClipboard::SupportedMime *PortalClipboard::findSupportedMime(const char *mime)
{
  if (!mime)
    return nullptr;

  for (const auto &entry : kSupportedMimes) {
    if (g_strcmp0(mime, entry.mime) == 0)
      return &entry;
  }

  return nullptr;
}

const PortalClipboard::SupportedMime *PortalClipboard::pickSupportedMime(const char *const *available)
{
  if (!available)
    return nullptr;

  for (const auto &entry : kSupportedMimes) {
    if (g_strv_contains(available, entry.mime))
      return &entry;
  }

  return nullptr;
}

QByteArray PortalClipboard::dibToBmp(const QByteArray &dib)
{
  if (dib.size() < static_cast<qint64>(sizeof(quint32)))
    return {};

  quint32 headerSize;
  std::memcpy(&headerSize, dib.constData(), sizeof(headerSize));
  headerSize = qFromLittleEndian(headerSize);
  if (headerSize < kMinDibHeaderSize || headerSize > static_cast<quint32>(dib.size()))
    return {};

  const auto fileSize = static_cast<quint32>(kBmpFileHeaderSize + dib.size());
  const quint32 pixelOffset = kBmpFileHeaderSize + headerSize;

  QByteArray bmp;
  QDataStream ds(&bmp, QIODevice::WriteOnly);
  ds.setByteOrder(QDataStream::LittleEndian);
  ds.writeRawData("BM", kBmpSignatureSize);
  ds << fileSize;
  ds << quint32(0);
  ds << pixelOffset;
  ds.writeRawData(dib.constData(), static_cast<int>(dib.size()));
  return bmp;
}

QByteArray PortalClipboard::bmpToDib(const QByteArray &bmp)
{
  if (bmp.size() < kBmpFileHeaderSize)
    return {};

  return bmp.mid(kBmpFileHeaderSize);
}

namespace {

QByteArray convertImage(const QByteArray &bytes, const char *fromFormat, const char *toFormat)
{
  QImage image;
  if (!image.loadFromData(bytes, fromFormat)) {
    LOG_WARN("failed to decode clipboard %s image", fromFormat);
    return {};
  }
  QByteArray out;
  QBuffer buf(&out);
  buf.open(QIODevice::WriteOnly);
  if (!image.save(&buf, toFormat)) {
    LOG_WARN("failed to encode clipboard image as %s", toFormat);
    return {};
  }
  return out;
}

} // namespace

QByteArray PortalClipboard::bytesForMime(EiClipboard *cache, const char *mime)
{
  using F = IClipboard::Format;
  const auto *requested = findSupportedMime(mime);
  if (!requested || !cache)
    return {};

  cache->open(0);
  const auto get = [&](F f) { return cache->has(f) ? QByteArray::fromStdString(cache->get(f)) : QByteArray(); };
  const auto png = get(F::PNG);
  const auto jpeg = get(F::JPEG);
  const auto bitmap = get(F::Bitmap);
  const auto direct = (requested->format == F::PNG || requested->format == F::JPEG) ? QByteArray()
                                                                                   : get(requested->format);
  cache->close();

  if (requested->format == F::PNG) {
    if (!png.isEmpty())
      return png;
    if (!jpeg.isEmpty())
      return convertImage(jpeg, "JPEG", "PNG");
    if (!bitmap.isEmpty())
      return convertImage(dibToBmp(bitmap), "BMP", "PNG");
    return {};
  }
  if (requested->format == F::JPEG) {
    if (!jpeg.isEmpty())
      return jpeg;
    if (!png.isEmpty())
      return convertImage(png, "PNG", "JPEG");
    if (!bitmap.isEmpty())
      return convertImage(dibToBmp(bitmap), "BMP", "JPEG");
    return {};
  }
  return direct;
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

void PortalClipboard::claimOwnership(EiClipboard *cache, XdpSession *session)
{
  if (!cache || !session)
    return;

  using F = IClipboard::Format;
  cache->open(0);
  const bool anyImage = cache->has(F::PNG) || cache->has(F::JPEG) || cache->has(F::Bitmap);
  QVarLengthArray<const char *, std::size(kSupportedMimes) + 1> mimeTypes;
  for (const auto &entry : kSupportedMimes) {
    const bool isImage = entry.format == F::PNG || entry.format == F::JPEG;
    if (isImage ? anyImage : cache->has(entry.format))
      mimeTypes.append(entry.mime);
  }
  cache->close();

  if (mimeTypes.isEmpty()) {
    LOG_DEBUG("clipboard cache empty, nothing to claim");
    return;
  }
  mimeTypes.append(nullptr);

  // libportal sends SetSelection without waiting for the reply; whether it took
  // effect shows up as SelectionOwnerChanged with session_is_owner=true.
  LOG_INFO("diag: portal SetSelection sent, mimes: %s", formatMimeTypes(mimeTypes.data()).constData());
  xdp_session_set_selection(session, mimeTypes.data());
}

void PortalClipboard::serveSelectionTransfer(EiClipboard *cache, XdpSession *session, const char *mime, uint32_t serial)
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

  if (!findSupportedMime(mime) || !cache) {
    finish(false, "unsupported mime", 0);
    return;
  }

  const auto data = bytesForMime(cache, mime);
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

bool PortalClipboard::readSelectionIntoCache(
    EiClipboard *cache, XdpSession *session, const char *const *mimeTypes, qint64 maxBytes
)
{
  if (!cache || !session || !mimeTypes || !mimeTypes[0])
    return false;

  if (!pickSupportedMime(mimeTypes)) {
    LOG_DEBUG("clipboard no supported mime types: %s", formatMimeTypes(mimeTypes).constData());
    return false;
  }

  using F = IClipboard::Format;
  QList<QPair<IClipboard::Format, QByteArray>> reads;
  QSet<IClipboard::Format> seen;
  bool haveImage = false;
  for (const auto &entry : kSupportedMimes) {
    const bool isImage = entry.format == F::PNG || entry.format == F::JPEG;
    if (seen.contains(entry.format) || (isImage && haveImage))
      continue;
    if (!g_strv_contains(mimeTypes, entry.mime))
      continue;

    auto bytes = readSelectionBytes(session, entry.mime, maxBytes);
    if (bytes.isEmpty()) {
      LOG_DEBUG("clipboard read returned no data for mime: %s", entry.mime);
      continue;
    }

    // fork (clipboard v2): images are kept as copied (no BMP round trip)
    if (!isImage) {
      while (bytes.endsWith('\0'))
        bytes.chop(1);
      if (entry.format == F::Text)
        bytes.replace("\r\n", "\n");
    }

    reads.append({entry.format, std::move(bytes)});
    seen.insert(entry.format);
    haveImage = haveImage || isImage;
  }

  if (reads.isEmpty()) {
    LOG_DEBUG("clipboard read produced no data, leaving existing clipboard intact");
    return false;
  }

  cache->open(0);
  cache->empty();
  for (const auto &[format, data] : reads)
    cache->add(format, data.toStdString());
  cache->close();

  LOG_DEBUG("clipboard read local selection, formats: %lld", static_cast<long long>(reads.size()));
  return true;
}

} // namespace deskflow
