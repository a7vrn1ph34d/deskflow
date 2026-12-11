/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

// fork: clipboard history -- every computer keeps its own, merged on connect.
//
// The core (deskflow-core) owns the database; the GUI opens it read only and
// sends changes back as IPC commands. Each computer records the copies made
// on it, also while disconnected. Every change (a copy, a copy again, delete,
// pin, rename) gets the next number of a per-computer counter; a change
// travels as a snapshot of its entry. On connect both ends exchange "the
// highest change number I have from each computer" (seen()) and send what the
// other lacks (changesSince()); afterwards each change is sent as it happens.
// Merging is order independent (min/max/union, later timestamp wins), so a
// snapshot may arrive twice or late. See docs/clipboard-design.md section 3.

#pragma once

#include "deskflow/ClipboardItem.h"

#include <QByteArray>
#include <QJsonObject>
#include <QRegularExpression>
#include <QString>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

class ClipboardHistory
{
public:
  //! Default number of unpinned entries kept (Maccy's default)
  static constexpr int kDefaultLimit = 200;
  //! Whole items up to this size travel with their history change; larger
  //! ones (images, files) only as a thumbnail, fetched when chosen
  static constexpr size_t kInlineContentBytes = 256 * 1024;
  //! Thumbnail: longest side and size (PNG)
  static constexpr int kThumbSide = 256;
  static constexpr size_t kThumbBytes = 32 * 1024;
  //! Deleted entries are kept as tombstones this long, so the deletion reaches
  //! a computer that was away
  static constexpr int64_t kTombstoneMs = 30LL * 24 * 3600 * 1000;

  struct Mime
  {
    std::string mime;
    size_t size = 0;
  };

  struct Entry
  {
    std::string id; //!< hex SHA-256 of the item (ClipboardItem::hash)
    std::string title;
    std::string customTitle; //!< set by the user; wins over title
    int64_t titleAt = 0;
    std::vector<Mime> mimes;
    std::vector<std::string> sources; //!< names of the computers it was copied on
    int64_t firstCopied = 0;
    int64_t lastCopied = 0;
    int copies = 0;
    bool pinned = false;
    int64_t pinAt = 0;
    int64_t deletedAt = 0;
    std::string thumb; //!< PNG, may be empty
    bool hasContent = false;

    bool live() const
    {
      return lastCopied > deletedAt;
    }
    const std::string &displayTitle() const
    {
      return customTitle.empty() ? title : customTitle;
    }
  };

  //! \p machineName is this computer's screen name, shown as an entry's source
  explicit ClipboardHistory(std::string machineName);
  ~ClipboardHistory();

  ClipboardHistory(const ClipboardHistory &) = delete;
  ClipboardHistory &operator=(const ClipboardHistory &) = delete;

  //! Where the history lives: ~/Library/Application Support/Deskflow/clipboard
  //! on macOS, $XDG_DATA_HOME/deskflow/clipboard (~/.local/share/...) elsewhere
  static QString defaultDir();
  //! The database file inside \p dir (the GUI opens it read only)
  static QString databasePath(const QString &dir);

  //! Opens (creates) the history in \p dir. Use from one thread only.
  bool open(const QString &dir);
  bool isOpen() const
  {
    return !m_connection.isEmpty();
  }

  const std::string &machineId() const
  {
    return m_machineId;
  }
  const std::string &machineName() const
  {
    return m_machineName;
  }

  void setLimit(int limit);
  //! Texts matching this regular expression are not recorded (Maccy's
  //! ignoreRegexp), whether copied here or arriving from a peer; empty = none
  void setIgnorePattern(const QString &pattern);
  //! Whether a title matches the ignore pattern
  bool ignored(const std::string &title) const;
  //! Deletes the unpinned entries that match the ignore pattern (the pattern
  //! may be newer than they are); the deletions reach the peers. Returns how many.
  int removeIgnored(int64_t atMs);

  //! Called after anything changed (the GUI is told to reload)
  void setChangedCallback(std::function<void()> callback)
  {
    m_changed = std::move(callback);
  }
  //! Called with each new change to send to the connected peers
  void setChangeCallback(std::function<void(const QByteArray &change)> callback)
  {
    m_onChange = std::move(callback);
  }

  //! @name changes made on this computer (each one is a numbered change)
  //@{
  //! \p item was copied here (or chosen from the history) at \p atMs.
  //! Transient and concealed items are not recorded.
  void recordCopy(const ClipboardItemPtr &item, int64_t atMs);
  bool setPinned(const std::string &id, bool pinned, int64_t atMs);
  bool setCustomTitle(const std::string &id, const std::string &title, int64_t atMs);
  bool remove(const std::string &id, int64_t atMs);
  //! Removes every unpinned entry (and the pinned ones too if \p includePinned)
  int clear(bool includePinned, int64_t atMs);
  //! Imports an entry with its own times (Maccy import); a numbered change
  bool importEntry(const ClipboardItemPtr &item, int64_t firstCopied, int64_t lastCopied, int copies, bool pinned,
                   const std::string &customTitle);
  //@}

  //! Keeps \p item's content (it came from a peer as the current clipboard)
  //! so the entry the peer's history change describes can be chosen offline
  void storeContent(const ClipboardItemPtr &item);
  //! The whole item of entry \p id, or nullptr if only its metadata is here
  ClipboardItemPtr content(const std::string &id) const;

  //! @name sync
  //@{
  //! Highest change number received from each computer (this one included):
  //! {"<machine id>": seq, ...}
  QJsonObject seen() const;
  //! The changes a peer that has \p peerSeen lacks, oldest first
  std::vector<QByteArray> changesSince(const QJsonObject &peerSeen) const;
  //! Merges a change from a peer. False if it could not be read.
  bool applyChange(const QByteArray &change);
  //@}

  //! Live entries: pinned first (by pin time), then by last copy, newest first
  std::vector<Entry> entries() const;
  std::optional<Entry> entry(const std::string &id) const;
  //! Grows on every change; the GUI compares it to know when to reload
  uint64_t revision() const
  {
    return m_revision;
  }

  //! @name helpers (public for tests)
  //@{
  static std::string hexId(const ClipboardItem &item);
  static std::string titleFor(const ClipboardItem &item);
  static std::string thumbnailFor(const ClipboardItem &item);
  //@}

private:
  bool load(const std::string &id, Entry &entry) const;
  bool save(const Entry &entry);
  int64_t nextSeq();
  //! Numbers a change to \p id made here, keeps it and passes it to the peers
  void commitLocalChange(const std::string &id);
  QByteArray changeMessage(const std::string &machine, int64_t seq, const Entry &entry, bool withContent) const;
  void noteChange(const std::string &machine, int64_t seq, const std::string &id);
  void trim(int64_t nowMs);
  void dropEntry(const std::string &id);
  QString contentPath(const std::string &id) const;
  void changed();

  std::string m_machineName;
  std::string m_machineId;
  QString m_dir;
  QString m_connection;
  int m_limit = kDefaultLimit;
  QRegularExpression m_ignore;
  uint64_t m_revision = 0;
  std::function<void()> m_changed;
  std::function<void(const QByteArray &)> m_onChange;
};
