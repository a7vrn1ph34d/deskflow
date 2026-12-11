/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "deskflow/MaccyImport.h"

#include "base/Log.h"
#include "deskflow/ClipboardHistory.h"
#include "deskflow/ClipboardItem.h"

#include <QBuffer>
#include <QFile>
#include <QImage>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QStringList>
#include <QTemporaryDir>
#include <QUrl>

#include <algorithm>
#include <map>

namespace {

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

namespace deskflow::clipboard {

int importMaccyHistory(const QString &path, ClipboardHistory &history)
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
        if (history.importEntry(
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

} // namespace deskflow::clipboard
