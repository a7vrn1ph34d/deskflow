/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "deskflow/ClipboardHistory.h"

#include "common/ClipboardHistoryDir.h"

#include "base/Log.h"

#include <QBuffer>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QTextDocumentFragment>
#include <QUrl>
#include <QUuid>

#include <algorithm>
#include <atomic>

namespace {

constexpr std::string_view kUriList = "text/uri-list";
constexpr std::string_view kTiff = "image/tiff";
constexpr int kTitleChars = 1000;

std::atomic<int> s_connectionCounter{0};

QByteArray bytes(std::string_view s)
{
  return QByteArray(s.data(), static_cast<qsizetype>(s.size()));
}

std::string str(const QByteArray &b)
{
  return std::string(b.constData(), static_cast<size_t>(b.size()));
}

std::string encodeMimes(const std::vector<ClipboardHistory::Mime> &mimes)
{
  std::string out;
  for (const auto &m : mimes)
    out += m.mime + "\t" + std::to_string(m.size) + "\n";
  return out;
}

std::vector<ClipboardHistory::Mime> decodeMimes(const QString &s)
{
  std::vector<ClipboardHistory::Mime> out;
  for (const auto &line : s.split('\n', Qt::SkipEmptyParts)) {
    const auto parts = line.split('\t');
    if (parts.size() == 2)
      out.push_back({parts[0].toStdString(), static_cast<size_t>(parts[1].toULongLong())});
  }
  return out;
}

std::string encodeList(const std::vector<std::string> &list)
{
  std::string out;
  for (const auto &s : list)
    out += s + "\n";
  return out;
}

std::vector<std::string> decodeList(const QString &s)
{
  std::vector<std::string> out;
  for (const auto &part : s.split('\n', Qt::SkipEmptyParts))
    out.push_back(part.toStdString());
  return out;
}

void addUnique(std::vector<std::string> &list, const std::string &value)
{
  if (!value.empty() && std::find(list.begin(), list.end(), value) == list.end())
    list.push_back(value);
}

int64_t minNonZero(int64_t a, int64_t b)
{
  if (a == 0)
    return b;
  if (b == 0)
    return a;
  return std::min(a, b);
}

} // namespace

ClipboardHistory::ClipboardHistory(std::string machineName) : m_machineName(std::move(machineName))
{
}

ClipboardHistory::~ClipboardHistory()
{
  if (!m_connection.isEmpty()) {
    {
      auto db = QSqlDatabase::database(m_connection, false);
      db.close();
    }
    QSqlDatabase::removeDatabase(m_connection);
  }
}

QString ClipboardHistory::defaultDir()
{
  return deskflow::clipboard::historyDir();
}

QString ClipboardHistory::databasePath(const QString &dir)
{
  return deskflow::clipboard::historyDatabase(dir);
}

bool ClipboardHistory::open(const QString &dir)
{
  if (!QDir().mkpath(dir + QStringLiteral("/content"))) {
    LOG_WARN("clipboard history: cannot create %s", qPrintable(dir));
    return false;
  }
  // only this user may read the history
  QFile::setPermissions(dir, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);

  const auto name = QStringLiteral("clipboard-history-%1").arg(++s_connectionCounter);
  {
    auto db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), name);
    db.setDatabaseName(databasePath(dir));
    if (!db.open()) {
      LOG_WARN("clipboard history: cannot open %s: %s", qPrintable(databasePath(dir)), qPrintable(db.lastError().text()));
      db = QSqlDatabase();
      QSqlDatabase::removeDatabase(name);
      return false;
    }
    QSqlQuery q(db);
    const char *const schema[] = {
        "PRAGMA journal_mode=WAL",
        "PRAGMA synchronous=NORMAL",
        "CREATE TABLE IF NOT EXISTS meta(key TEXT PRIMARY KEY, value TEXT)",
        "CREATE TABLE IF NOT EXISTS entries(id TEXT PRIMARY KEY, title TEXT, custom_title TEXT, title_at INTEGER,"
        " mimes TEXT, sources TEXT, first_copied INTEGER, last_copied INTEGER, copies INTEGER, pinned INTEGER,"
        " pin_at INTEGER, deleted_at INTEGER, thumb BLOB, has_content INTEGER)",
        "CREATE TABLE IF NOT EXISTS changes(machine TEXT, seq INTEGER, id TEXT, PRIMARY KEY(machine, seq))",
        "CREATE INDEX IF NOT EXISTS changes_by_id ON changes(machine, id)",
        "CREATE TABLE IF NOT EXISTS seen(machine TEXT PRIMARY KEY, seq INTEGER)",
    };
    for (const auto *sql : schema) {
      if (!q.exec(QString::fromLatin1(sql))) {
        LOG_WARN("clipboard history: %s: %s", sql, qPrintable(q.lastError().text()));
      }
    }
    q.exec(QStringLiteral("SELECT value FROM meta WHERE key='machine_id'"));
    if (q.next()) {
      m_machineId = q.value(0).toString().toStdString();
    } else {
      m_machineId = QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
      q.prepare(QStringLiteral("INSERT INTO meta(key, value) VALUES('machine_id', ?)"));
      q.addBindValue(QString::fromStdString(m_machineId));
      q.exec();
    }
    q.exec(QStringLiteral("SELECT value FROM meta WHERE key='revision'"));
    m_revision = q.next() ? q.value(0).toULongLong() : 0;
  }
  m_dir = dir;
  m_connection = name;
  LOG_INFO("clipboard history in %s (this computer %s)", qPrintable(dir), m_machineId.c_str());
  trim(QDateTime::currentMSecsSinceEpoch());
  return true;
}

void ClipboardHistory::setLimit(int limit)
{
  m_limit = std::max(1, limit);
}

void ClipboardHistory::setIgnorePattern(const QString &pattern)
{
  m_ignore = QRegularExpression(pattern);
  if (!pattern.isEmpty() && !m_ignore.isValid()) {
    LOG_WARN("clipboard history: ignore pattern is not valid: %s", qPrintable(m_ignore.errorString()));
    m_ignore = QRegularExpression();
  }
}

bool ClipboardHistory::ignored(const std::string &title) const
{
  if (m_ignore.pattern().isEmpty() || title.empty())
    return false;
  return m_ignore.match(QString::fromStdString(title)).hasMatch();
}

int ClipboardHistory::removeIgnored(int64_t atMs)
{
  if (m_ignore.pattern().isEmpty())
    return 0;
  int removed = 0;
  for (const auto &e : entries()) {
    if (!e.pinned && ignored(e.title) && remove(e.id, atMs))
      ++removed;
  }
  return removed;
}

std::string ClipboardHistory::hexId(const ClipboardItem &item)
{
  return bytes(item.hash()).toHex().toStdString();
}

std::string ClipboardHistory::titleFor(const ClipboardItem &item)
{
  QString title;
  if (const auto *uris = item.find(kUriList); uris != nullptr) {
    QStringList files;
    for (const auto &line : QString::fromUtf8(bytes(uris->data)).split(QRegularExpression("[\r\n]+"), Qt::SkipEmptyParts)) {
      if (line.startsWith('#'))
        continue;
      // a local file shows as its path, like the text Finder puts beside it
      const QUrl url(line);
      files << (url.isLocalFile() ? url.toLocalFile() : QUrl::fromPercentEncoding(line.toUtf8()));
    }
    title = files.join('\n');
  } else if (const auto *text = item.find(deskflow::mime::kText); text != nullptr) {
    title = QString::fromUtf8(bytes(text->data.substr(0, kTitleChars * 4)));
  } else if (const auto *html = item.find(deskflow::mime::kHtml); html != nullptr) {
    title = QTextDocumentFragment::fromHtml(QString::fromUtf8(bytes(html->data))).toPlainText();
  }
  title.remove(QChar(0xFFFC));
  return title.left(kTitleChars).toStdString();
}

std::string ClipboardHistory::thumbnailFor(const ClipboardItem &item)
{
  const ClipboardItem::Rep *image = nullptr;
  for (const auto mime : {deskflow::mime::kPng, deskflow::mime::kJpeg, kTiff, deskflow::mime::kBmp}) {
    if ((image = item.find(mime)) != nullptr)
      break;
  }
  if (image == nullptr)
    return {};
  QImage source;
  if (!source.loadFromData(bytes(image->data)) || source.isNull())
    return {};
  int side = kThumbSide;
  while (side >= 32) {
    QImage scaled = source;
    if (source.width() > side || source.height() > side)
      scaled = source.scaled(side, side, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    QByteArray png;
    QBuffer buffer(&png);
    buffer.open(QIODevice::WriteOnly);
    scaled.save(&buffer, "PNG");
    if (static_cast<size_t>(png.size()) <= kThumbBytes)
      return str(png);
    side = side * 3 / 4;
  }
  return {};
}

QString ClipboardHistory::contentPath(const std::string &id) const
{
  return m_dir + QStringLiteral("/content/") + QString::fromStdString(id);
}

void ClipboardHistory::storeContent(const ClipboardItemPtr &item)
{
  if (!isOpen() || !item || (item->flags() & (ClipboardItem::kTransient | ClipboardItem::kConcealed)))
    return;
  const auto id = hexId(*item);
  const auto path = contentPath(id);
  if (!QFile::exists(path)) {
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes(item->serialize())) < 0 || !file.commit()) {
      LOG_WARN("clipboard history: cannot write %s", qPrintable(path));
      return;
    }
  }
  QSqlQuery q(QSqlDatabase::database(m_connection));
  q.prepare(QStringLiteral("UPDATE entries SET has_content=1 WHERE id=? AND has_content=0"));
  q.addBindValue(QString::fromStdString(id));
  q.exec();
  if (q.numRowsAffected() > 0)
    changed();
}

ClipboardItemPtr ClipboardHistory::content(const std::string &id) const
{
  if (!isOpen())
    return nullptr;
  QFile file(contentPath(id));
  if (!file.open(QIODevice::ReadOnly))
    return nullptr;
  auto item = ClipboardItem::parse(str(file.readAll()), 0);
  if (item && hexId(*item) != id)
    return nullptr; // damaged
  return item;
}

bool ClipboardHistory::load(const std::string &id, Entry &e) const
{
  QSqlQuery q(QSqlDatabase::database(m_connection));
  q.prepare(QStringLiteral(
      "SELECT title, custom_title, title_at, mimes, sources, first_copied, last_copied, copies, pinned, pin_at,"
      " deleted_at, thumb, has_content FROM entries WHERE id=?"
  ));
  q.addBindValue(QString::fromStdString(id));
  if (!q.exec() || !q.next())
    return false;
  e.id = id;
  e.title = q.value(0).toString().toStdString();
  e.customTitle = q.value(1).toString().toStdString();
  e.titleAt = q.value(2).toLongLong();
  e.mimes = decodeMimes(q.value(3).toString());
  e.sources = decodeList(q.value(4).toString());
  e.firstCopied = q.value(5).toLongLong();
  e.lastCopied = q.value(6).toLongLong();
  e.copies = q.value(7).toInt();
  e.pinned = q.value(8).toInt() != 0;
  e.pinAt = q.value(9).toLongLong();
  e.deletedAt = q.value(10).toLongLong();
  e.thumb = str(q.value(11).toByteArray());
  e.hasContent = q.value(12).toInt() != 0;
  return true;
}

bool ClipboardHistory::save(const Entry &e)
{
  QSqlQuery q(QSqlDatabase::database(m_connection));
  q.prepare(QStringLiteral(
      "INSERT OR REPLACE INTO entries(id, title, custom_title, title_at, mimes, sources, first_copied, last_copied,"
      " copies, pinned, pin_at, deleted_at, thumb, has_content) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?)"
  ));
  q.addBindValue(QString::fromStdString(e.id));
  q.addBindValue(QString::fromStdString(e.title));
  q.addBindValue(QString::fromStdString(e.customTitle));
  q.addBindValue(static_cast<qlonglong>(e.titleAt));
  q.addBindValue(QString::fromStdString(encodeMimes(e.mimes)));
  q.addBindValue(QString::fromStdString(encodeList(e.sources)));
  q.addBindValue(static_cast<qlonglong>(e.firstCopied));
  q.addBindValue(static_cast<qlonglong>(e.lastCopied));
  q.addBindValue(e.copies);
  q.addBindValue(e.pinned ? 1 : 0);
  q.addBindValue(static_cast<qlonglong>(e.pinAt));
  q.addBindValue(static_cast<qlonglong>(e.deletedAt));
  q.addBindValue(bytes(e.thumb));
  q.addBindValue(e.hasContent ? 1 : 0);
  if (!q.exec()) {
    LOG_WARN("clipboard history: cannot save an entry: %s", qPrintable(q.lastError().text()));
    return false;
  }
  return true;
}

int64_t ClipboardHistory::nextSeq()
{
  QSqlQuery q(QSqlDatabase::database(m_connection));
  q.exec(QStringLiteral("SELECT seq FROM seen WHERE machine='") + QString::fromStdString(m_machineId) + "'");
  return (q.next() ? q.value(0).toLongLong() : 0) + 1;
}

void ClipboardHistory::noteChange(const std::string &machine, int64_t seq, const std::string &id)
{
  auto db = QSqlDatabase::database(m_connection);
  QSqlQuery q(db);
  // only the latest change to an entry per computer is needed: it is sent as
  // a snapshot of the whole entry
  q.prepare(QStringLiteral("DELETE FROM changes WHERE machine=? AND id=?"));
  q.addBindValue(QString::fromStdString(machine));
  q.addBindValue(QString::fromStdString(id));
  q.exec();
  q.prepare(QStringLiteral("INSERT OR REPLACE INTO changes(machine, seq, id) VALUES(?,?,?)"));
  q.addBindValue(QString::fromStdString(machine));
  q.addBindValue(static_cast<qlonglong>(seq));
  q.addBindValue(QString::fromStdString(id));
  q.exec();
  q.prepare(QStringLiteral(
      "INSERT INTO seen(machine, seq) VALUES(?, ?) ON CONFLICT(machine) DO UPDATE SET seq=max(seq, excluded.seq)"
  ));
  q.addBindValue(QString::fromStdString(machine));
  q.addBindValue(static_cast<qlonglong>(seq));
  q.exec();
}

void ClipboardHistory::commitLocalChange(const std::string &id)
{
  const auto seq = nextSeq();
  noteChange(m_machineId, seq, id);
  Entry e;
  if (m_onChange && load(id, e)) {
    m_onChange(changeMessage(m_machineId, seq, e, true));
  }
}

QByteArray ClipboardHistory::changeMessage(const std::string &machine, int64_t seq, const Entry &e, bool withContent)
  const
{
  QJsonObject o;
  o["m"] = QString::fromStdString(machine);
  o["s"] = static_cast<qint64>(seq);
  o["id"] = QString::fromStdString(e.id);
  o["t"] = QString::fromStdString(e.title);
  o["ct"] = QString::fromStdString(e.customTitle);
  o["ta"] = static_cast<qint64>(e.titleAt);
  QJsonArray mimes;
  for (const auto &m : e.mimes)
    mimes.append(QJsonArray{QString::fromStdString(m.mime), static_cast<qint64>(m.size)});
  o["mi"] = mimes;
  QJsonArray sources;
  for (const auto &s : e.sources)
    sources.append(QString::fromStdString(s));
  o["src"] = sources;
  o["fc"] = static_cast<qint64>(e.firstCopied);
  o["lc"] = static_cast<qint64>(e.lastCopied);
  o["cc"] = e.copies;
  o["p"] = e.pinned;
  o["pa"] = static_cast<qint64>(e.pinAt);
  o["da"] = static_cast<qint64>(e.deletedAt);
  if (!e.thumb.empty())
    o["th"] = QString::fromLatin1(bytes(e.thumb).toBase64());
  if (withContent && e.hasContent && e.live()) {
    size_t total = 0;
    for (const auto &m : e.mimes)
      total += m.size;
    if (total <= kInlineContentBytes) {
      if (auto item = content(e.id))
        o["c"] = QString::fromLatin1(bytes(item->serialize()).toBase64());
    }
  }
  return QJsonDocument(o).toJson(QJsonDocument::Compact);
}

void ClipboardHistory::recordCopy(const ClipboardItemPtr &item, int64_t atMs)
{
  if (!isOpen() || !item || item->reps().empty())
    return;
  if (item->flags() & (ClipboardItem::kTransient | ClipboardItem::kConcealed))
    return;
  const auto title = titleFor(*item);
  if (ignored(title)) {
    LOG_DEBUG("clipboard history: ignored by pattern");
    return;
  }
  if (item->reps().size() == 1 && deskflow::mime::isText(item->reps()[0].mime) &&
      QString::fromStdString(title).trimmed().isEmpty()) {
    return; // whitespace only (Maccy does not record it either)
  }

  storeContent(item);
  Entry e;
  const auto id = hexId(*item);
  if (!load(id, e)) {
    e.id = id;
    e.firstCopied = atMs;
  }
  if (e.title.empty())
    e.title = title;
  e.mimes.clear();
  for (const auto &rep : item->reps())
    e.mimes.push_back({std::string(rep.mime), rep.data.size()});
  if (e.thumb.empty())
    e.thumb = thumbnailFor(*item);
  addUnique(e.sources, m_machineName);
  e.firstCopied = minNonZero(e.firstCopied, atMs);
  e.lastCopied = std::max(e.lastCopied, atMs);
  if (e.lastCopied <= e.deletedAt)
    e.lastCopied = e.deletedAt + 1; // copied again after it was deleted
  ++e.copies;
  e.hasContent = true;
  if (!save(e))
    return;
  commitLocalChange(id);
  trim(atMs);
  changed();
}

bool ClipboardHistory::importEntry(const ClipboardItemPtr &item, int64_t firstCopied, int64_t lastCopied, int copies,
                                   bool pinned, const std::string &customTitle)
{
  if (!isOpen() || !item || item->reps().empty())
    return false;
  storeContent(item);
  Entry e;
  const auto id = hexId(*item);
  const bool existed = load(id, e);
  if (!existed) {
    e.id = id;
    e.title = titleFor(*item);
    for (const auto &rep : item->reps())
      e.mimes.push_back({std::string(rep.mime), rep.data.size()});
    e.thumb = thumbnailFor(*item);
  }
  addUnique(e.sources, m_machineName);
  e.firstCopied = minNonZero(e.firstCopied, firstCopied);
  e.lastCopied = std::max(e.lastCopied, lastCopied);
  e.copies = std::max(e.copies, copies);
  if (pinned && !e.pinned) {
    e.pinned = true;
    e.pinAt = lastCopied;
  }
  if (!customTitle.empty() && e.customTitle.empty()) {
    e.customTitle = customTitle;
    e.titleAt = lastCopied;
  }
  e.hasContent = true;
  if (!save(e))
    return false;
  commitLocalChange(id);
  trim(QDateTime::currentMSecsSinceEpoch());
  changed();
  return true;
}

bool ClipboardHistory::setPinned(const std::string &id, bool pinned, int64_t atMs)
{
  Entry e;
  if (!isOpen() || !load(id, e) || !e.live() || e.pinned == pinned)
    return false;
  e.pinned = pinned;
  e.pinAt = std::max(atMs, e.pinAt + 1);
  save(e);
  commitLocalChange(id);
  trim(atMs);
  changed();
  return true;
}

bool ClipboardHistory::setCustomTitle(const std::string &id, const std::string &title, int64_t atMs)
{
  Entry e;
  if (!isOpen() || !load(id, e) || !e.live())
    return false;
  e.customTitle = title;
  e.titleAt = std::max(atMs, e.titleAt + 1);
  save(e);
  commitLocalChange(id);
  changed();
  return true;
}

bool ClipboardHistory::remove(const std::string &id, int64_t atMs)
{
  Entry e;
  if (!isOpen() || !load(id, e) || !e.live())
    return false;
  e.deletedAt = std::max(atMs, e.lastCopied);
  e.pinned = false;
  e.pinAt = std::max(atMs, e.pinAt + 1);
  e.thumb.clear();
  e.hasContent = false;
  QFile::remove(contentPath(id));
  save(e);
  commitLocalChange(id);
  changed();
  return true;
}

int ClipboardHistory::clear(bool includePinned, int64_t atMs)
{
  int removed = 0;
  for (const auto &e : entries()) {
    if (e.pinned && !includePinned)
      continue;
    if (remove(e.id, atMs))
      ++removed;
  }
  return removed;
}

QJsonObject ClipboardHistory::seen() const
{
  QJsonObject o;
  if (!isOpen())
    return o;
  QSqlQuery q(QSqlDatabase::database(m_connection));
  q.exec(QStringLiteral("SELECT machine, seq FROM seen"));
  while (q.next())
    o[q.value(0).toString()] = q.value(1).toLongLong();
  return o;
}

std::vector<QByteArray> ClipboardHistory::changesSince(const QJsonObject &peerSeen) const
{
  std::vector<QByteArray> out;
  if (!isOpen())
    return out;
  QSqlQuery q(QSqlDatabase::database(m_connection));
  q.exec(QStringLiteral("SELECT machine, seq, id FROM changes ORDER BY seq"));
  while (q.next()) {
    const auto machine = q.value(0).toString();
    const auto seq = q.value(1).toLongLong();
    if (seq <= peerSeen.value(machine).toInteger(0))
      continue;
    Entry e;
    if (load(q.value(2).toString().toStdString(), e))
      out.push_back(changeMessage(machine.toStdString(), seq, e, true));
  }
  return out;
}

bool ClipboardHistory::applyChange(const QByteArray &change)
{
  if (!isOpen())
    return false;
  QJsonParseError error;
  const auto doc = QJsonDocument::fromJson(change, &error);
  if (!doc.isObject()) {
    LOG_WARN("clipboard history: unreadable change: %s", qPrintable(error.errorString()));
    return false;
  }
  const auto o = doc.object();
  const auto machine = o["m"].toString().toStdString();
  const auto seq = o["s"].toInteger();
  Entry r;
  r.id = o["id"].toString().toStdString();
  if (machine.empty() || seq <= 0 || r.id.size() != 64)
    return false;
  if (machine == m_machineId)
    return true; // our own change coming back

  r.title = o["t"].toString().toStdString();
  r.customTitle = o["ct"].toString().toStdString();
  r.titleAt = o["ta"].toInteger();
  for (const auto &m : o["mi"].toArray()) {
    const auto pair = m.toArray();
    r.mimes.push_back({pair.at(0).toString().toStdString(), static_cast<size_t>(pair.at(1).toInteger())});
  }
  for (const auto &s : o["src"].toArray())
    r.sources.push_back(s.toString().toStdString());
  r.firstCopied = o["fc"].toInteger();
  r.lastCopied = o["lc"].toInteger();
  r.copies = o["cc"].toInt();
  r.pinned = o["p"].toBool();
  r.pinAt = o["pa"].toInteger();
  r.deletedAt = o["da"].toInteger();
  r.thumb = str(QByteArray::fromBase64(o["th"].toString().toLatin1()));
  // the peer may not ignore what we ignore: keep it here as deleted (a pin
  // made on purpose wins over the pattern)
  const bool skip = !r.pinned && ignored(r.title);
  if (o.contains("c") && !skip) {
    auto item = ClipboardItem::parse(str(QByteArray::fromBase64(o["c"].toString().toLatin1())), 0);
    if (item && hexId(*item) == r.id)
      storeContent(item);
  }

  Entry e;
  if (!load(r.id, e)) {
    e = r;
    e.copies = r.copies;
  } else {
    e.firstCopied = minNonZero(e.firstCopied, r.firstCopied);
    e.lastCopied = std::max(e.lastCopied, r.lastCopied);
    e.copies = std::max(e.copies, r.copies);
    for (const auto &s : r.sources)
      addUnique(e.sources, s);
    if (e.mimes.empty())
      e.mimes = r.mimes;
    if (e.title.empty())
      e.title = r.title;
    if (r.titleAt > e.titleAt) {
      e.customTitle = r.customTitle;
      e.titleAt = r.titleAt;
    }
    if (r.pinAt > e.pinAt) {
      e.pinned = r.pinned;
      e.pinAt = r.pinAt;
    }
    e.deletedAt = std::max(e.deletedAt, r.deletedAt);
  }
  if (skip && e.live() && !e.pinned)
    e.deletedAt = e.lastCopied;
  if (e.live()) {
    if (e.thumb.empty())
      e.thumb = r.thumb;
    e.hasContent = QFile::exists(contentPath(e.id));
  } else {
    e.thumb.clear();
    e.hasContent = false;
    QFile::remove(contentPath(e.id));
  }
  save(e);
  noteChange(machine, seq, e.id);
  trim(QDateTime::currentMSecsSinceEpoch());
  changed();
  return true;
}

std::vector<ClipboardHistory::Entry> ClipboardHistory::entries() const
{
  std::vector<Entry> out;
  if (!isOpen())
    return out;
  QSqlQuery q(QSqlDatabase::database(m_connection));
  q.exec(QStringLiteral(
      "SELECT id FROM entries WHERE last_copied > deleted_at"
      " ORDER BY pinned DESC, CASE WHEN pinned THEN pin_at ELSE -last_copied END"
  ));
  while (q.next()) {
    Entry e;
    if (load(q.value(0).toString().toStdString(), e))
      out.push_back(std::move(e));
  }
  return out;
}

std::optional<ClipboardHistory::Entry> ClipboardHistory::entry(const std::string &id) const
{
  Entry e;
  if (!isOpen() || !load(id, e))
    return std::nullopt;
  return e;
}

void ClipboardHistory::dropEntry(const std::string &id)
{
  QSqlQuery q(QSqlDatabase::database(m_connection));
  q.prepare(QStringLiteral("DELETE FROM entries WHERE id=?"));
  q.addBindValue(QString::fromStdString(id));
  q.exec();
  q.prepare(QStringLiteral("DELETE FROM changes WHERE id=?"));
  q.addBindValue(QString::fromStdString(id));
  q.exec();
  QFile::remove(contentPath(id));
}

void ClipboardHistory::trim(int64_t nowMs)
{
  std::vector<std::string> drop;
  {
    QSqlQuery q(QSqlDatabase::database(m_connection));
    q.prepare(QStringLiteral(
        "SELECT id FROM entries WHERE last_copied > deleted_at AND pinned=0 ORDER BY last_copied DESC LIMIT -1 OFFSET ?"
    ));
    q.addBindValue(m_limit);
    q.exec();
    while (q.next())
      drop.push_back(q.value(0).toString().toStdString());
    q.prepare(QStringLiteral("SELECT id FROM entries WHERE last_copied <= deleted_at AND deleted_at < ?"));
    q.addBindValue(static_cast<qlonglong>(nowMs - kTombstoneMs));
    q.exec();
    while (q.next())
      drop.push_back(q.value(0).toString().toStdString());
  }
  for (const auto &id : drop)
    dropEntry(id);
}

void ClipboardHistory::changed()
{
  ++m_revision;
  QSqlQuery q(QSqlDatabase::database(m_connection));
  q.prepare(QStringLiteral("INSERT OR REPLACE INTO meta(key, value) VALUES('revision', ?)"));
  q.addBindValue(QString::number(m_revision));
  q.exec();
  if (m_changed)
    m_changed();
}
