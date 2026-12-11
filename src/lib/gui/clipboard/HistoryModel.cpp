/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "HistoryModel.h"

#include "common/ClipboardHistoryDir.h"

#include <QDirIterator>
#include <QFileInfo>
#include <QLocale>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>

namespace deskflow::gui::clipboard {

QString placeholderTitle(const HistoryEntry &e)
{
  const auto size = QLocale().formattedDataSize(e.bytes, 0);
  for (const auto &mime : e.mimes) {
    if (mime.startsWith(QStringLiteral("image/")))
      return QObject::tr("Image · %1").arg(size);
  }
  return e.mimes.isEmpty() ? QObject::tr("(empty)") : QObject::tr("%1 · %2").arg(e.mimes.first(), size);
}


HistoryModel::HistoryModel(QObject *parent, const QString &dir)
    : QObject(parent),
      m_dir(dir.isEmpty() ? deskflow::clipboard::historyDir() : dir),
      m_connection(QStringLiteral("gui-clipboard-history-%1").arg(QUuid::createUuid().toString(QUuid::Id128)))
{
}

HistoryModel::~HistoryModel()
{
  if (QSqlDatabase::contains(m_connection)) {
    QSqlDatabase::database(m_connection, false).close();
    QSqlDatabase::removeDatabase(m_connection);
  }
}

QString HistoryModel::databasePath() const
{
  return deskflow::clipboard::historyDatabase(m_dir);
}

qint64 HistoryModel::diskBytes() const
{
  qint64 total = 0;
  QDirIterator it(m_dir, QDir::Files, QDirIterator::Subdirectories);
  while (it.hasNext())
    total += QFileInfo(it.next()).size();
  return total;
}

void HistoryModel::reloadIfStale()
{
  if (m_stale)
    reload();
}

void HistoryModel::reload()
{
  m_stale = false;
  m_entries.clear();
  if (!QFileInfo::exists(databasePath())) {
    Q_EMIT changed();
    return;
  }

  if (!QSqlDatabase::contains(m_connection)) {
    auto db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), m_connection);
    db.setDatabaseName(databasePath());
    db.setConnectOptions(QStringLiteral("QSQLITE_OPEN_READONLY;QSQLITE_BUSY_TIMEOUT=500"));
  }
  auto db = QSqlDatabase::database(m_connection);
  if (!db.isOpen() && !db.open()) {
    qWarning("clipboard history: cannot open %s: %s", qPrintable(databasePath()), qPrintable(db.lastError().text()));
    return;
  }

  QSqlQuery q(db);
  if (!q.exec(QStringLiteral(
          "SELECT id, title, custom_title, mimes, sources, first_copied, last_copied, copies, pinned, pin_at, thumb,"
          " has_content FROM entries WHERE last_copied > deleted_at"
          " ORDER BY pinned DESC, CASE WHEN pinned THEN pin_at ELSE -last_copied END"
      ))) {
    qWarning("clipboard history: %s", qPrintable(q.lastError().text()));
    return;
  }
  while (q.next()) {
    HistoryEntry e;
    e.id = q.value(0).toString();
    const auto custom = q.value(2).toString();
    e.title = custom.isEmpty() ? q.value(1).toString() : custom;
    for (const auto &line : q.value(3).toString().split('\n', Qt::SkipEmptyParts)) {
      const auto parts = line.split('\t');
      e.mimes << parts.value(0);
      e.bytes += parts.value(1).toLongLong();
    }
    e.sources = q.value(4).toString().split('\n', Qt::SkipEmptyParts);
    e.firstCopied = q.value(5).toLongLong();
    e.lastCopied = q.value(6).toLongLong();
    e.copies = q.value(7).toInt();
    e.pinned = q.value(8).toInt() != 0;
    e.pinAt = q.value(9).toLongLong();
    if (const auto thumb = q.value(10).toByteArray(); !thumb.isEmpty())
      e.thumb = QImage::fromData(thumb);
    e.hasContent = q.value(11).toInt() != 0;
    if (e.title.isEmpty() && e.thumb.isNull())
      e.title = placeholderTitle(e); // e.g. an image with no thumbnail: not a blank row
    m_entries.append(std::move(e));
  }
  // let the core checkpoint the WAL: no reader left holding it
  db.close();
  Q_EMIT changed();
}

} // namespace deskflow::gui::clipboard
