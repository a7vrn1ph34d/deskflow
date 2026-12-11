/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

// fork: the clipboard history as the GUI sees it -- read only. The core owns
// the database (deskflow/ClipboardHistory.cpp has the schema) and tells the
// GUI when it changed (IPC clipHistoryChanged); every change the user makes
// here goes to the core as a command (ClipboardHistoryService.h).

#pragma once

#include <QDateTime>
#include <QImage>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>

namespace deskflow::gui::clipboard {

struct HistoryEntry
{
  QString id;
  QString title; //!< what is shown and searched: the user's title, else the generated one
  QStringList mimes;
  qint64 bytes = 0;
  QStringList sources; //!< computers it was copied on
  qint64 firstCopied = 0;
  qint64 lastCopied = 0;
  int copies = 0;
  bool pinned = false;
  qint64 pinAt = 0;
  QImage thumb;
  bool hasContent = false; //!< false: only the peer has it, it is fetched when chosen

  bool isImage() const
  {
    return !thumb.isNull();
  }
};

//! What an entry with no title and no thumbnail is shown as ("Image · 25 KB")
QString placeholderTitle(const HistoryEntry &e);

class HistoryModel : public QObject
{
  Q_OBJECT
public:
  explicit HistoryModel(QObject *parent = nullptr, const QString &dir = QString());
  ~HistoryModel() override;

  //! Pinned first (in pin order), then by last copy, newest first
  const QList<HistoryEntry> &entries() const
  {
    return m_entries;
  }
  //! Re-read when the core said it changed (only once something asks)
  void markStale()
  {
    m_stale = true;
    Q_EMIT changed();
  }
  void reloadIfStale();
  void reload();

  QString databasePath() const;
  qint64 diskBytes() const;

Q_SIGNALS:
  void changed();

private:
  QString m_dir;
  QString m_connection;
  QList<HistoryEntry> m_entries;
  bool m_stale = true;
};

} // namespace deskflow::gui::clipboard
