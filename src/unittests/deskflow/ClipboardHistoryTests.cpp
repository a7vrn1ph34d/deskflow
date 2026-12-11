/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "ClipboardHistoryTests.h"

#include "deskflow/ClipboardHistory.h"
#include "deskflow/MaccyImport.h"

#include <QBuffer>
#include <QImage>
#include <QImageReader>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>

#include <map>

#include <string>
#include <vector>

namespace {

ClipboardItemPtr text(const std::string &t, uint32_t flags = 0)
{
  ClipboardItem::Builder b;
  b.add(deskflow::mime::kText, t);
  return b.build(flags);
}

ClipboardItemPtr image(int w, int h, size_t padTo = 0)
{
  QImage img(w, h, QImage::Format_RGB32);
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x)
      img.setPixel(x, y, qRgb((x * 7 + y) & 0xff, (x * y) & 0xff, (y * 3) & 0xff));
  QByteArray png;
  QBuffer buffer(&png);
  buffer.open(QIODevice::WriteOnly);
  img.save(&buffer, "PNG");
  std::string data(png.constData(), static_cast<size_t>(png.size()));
  if (data.size() < padTo)
    data.append(padTo - data.size(), '\0'); // trailing bytes after IEND still decode
  ClipboardItem::Builder b;
  b.add(deskflow::mime::kPng, data);
  return b.build(0);
}

std::vector<std::string> titles(const ClipboardHistory &h)
{
  std::vector<std::string> out;
  for (const auto &e : h.entries())
    out.push_back(e.displayTitle());
  return out;
}

//! Two computers' histories and the messages between them
struct Pair
{
  QTemporaryDir dirA;
  QTemporaryDir dirB;
  ClipboardHistory a{"m2"};
  ClipboardHistory b{"linux"};
  std::vector<QByteArray> aToB;
  std::vector<QByteArray> bToA;
  bool connected = false;

  Pair()
  {
    QVERIFY(a.open(dirA.path()));
    QVERIFY(b.open(dirB.path()));
    a.setChangeCallback([this](const QByteArray &c) {
      if (connected)
        aToB.push_back(c);
    });
    b.setChangeCallback([this](const QByteArray &c) {
      if (connected)
        bToA.push_back(c);
    });
  }
  void connect()
  {
    connected = true;
    for (auto &c : a.changesSince(b.seen()))
      aToB.push_back(c);
    for (auto &c : b.changesSince(a.seen()))
      bToA.push_back(c);
    deliver();
  }
  void deliver()
  {
    while (!aToB.empty() || !bToA.empty()) {
      auto toB = std::move(aToB);
      auto toA = std::move(bToA);
      aToB.clear();
      bToA.clear();
      for (const auto &c : toB)
        QVERIFY(b.applyChange(c));
      for (const auto &c : toA)
        QVERIFY(a.applyChange(c));
    }
  }
};

} // namespace

void ClipboardHistoryTests::initTestCase()
{
  m_log.setFilter(LogLevel::Level::Info);
}

void ClipboardHistoryTests::copiesAreRecordedAndMerged()
{
  QTemporaryDir dir;
  ClipboardHistory h("m2");
  QVERIFY(h.open(dir.path()));
  h.recordCopy(text("one"), 1000);
  h.recordCopy(text("two"), 2000);
  h.recordCopy(text("one"), 3000); // again: back on top, two copies
  QCOMPARE(titles(h), (std::vector<std::string>{"one", "two"}));
  const auto one = h.entries().front();
  QCOMPARE(one.copies, 2);
  QCOMPARE(one.firstCopied, int64_t{1000});
  QCOMPARE(one.lastCopied, int64_t{3000});
  QCOMPARE(one.sources, (std::vector<std::string>{"m2"}));
  QVERIFY(one.hasContent);
  QCOMPARE(h.content(one.id)->serialize(), text("one")->serialize());
}

void ClipboardHistoryTests::hiddenItemsAreNotRecorded()
{
  QTemporaryDir dir;
  ClipboardHistory h("m2");
  QVERIFY(h.open(dir.path()));
  h.setIgnorePattern("^homelab-selftest-");
  h.recordCopy(text("secret", ClipboardItem::kConcealed), 1);
  h.recordCopy(text("dictation", ClipboardItem::kTransient), 2);
  h.recordCopy(text("homelab-selftest-123"), 3);
  h.recordCopy(text("  \n "), 4);
  QVERIFY(h.entries().empty());
}

void ClipboardHistoryTests::ignorePatternCoversPeersAndOlderEntries()
{
  Pair p;
  // recorded before anyone set the pattern
  p.a.recordCopy(text("homelab-selftest-old"), 1000);
  p.a.recordCopy(text("homelab-selftest-pinned"), 1100);
  QVERIFY(p.a.setPinned(ClipboardHistory::hexId(*text("homelab-selftest-pinned")), true, 1200));
  p.a.recordCopy(text("real"), 1300);
  p.connect();
  QCOMPARE(titles(p.b).size(), size_t{3});

  // the pattern is set on a only: older matches go, here and (as deletions) on b
  p.a.setIgnorePattern("^homelab-selftest-");
  QCOMPARE(p.a.removeIgnored(2000), 1);
  p.deliver();
  QCOMPARE(titles(p.a), (std::vector<std::string>{"homelab-selftest-pinned", "real"}));
  QCOMPARE(titles(p.b), titles(p.a));

  // b, without the pattern, records a match: a keeps it out (and stores no content)
  p.b.recordCopy(text("homelab-selftest-new"), 3000);
  p.deliver();
  QCOMPARE(titles(p.b), (std::vector<std::string>{"homelab-selftest-pinned", "homelab-selftest-new", "real"}));
  QCOMPARE(titles(p.a), (std::vector<std::string>{"homelab-selftest-pinned", "real"}));
  QVERIFY(!p.a.content(ClipboardHistory::hexId(*text("homelab-selftest-new"))));
  // copied again on b later: still kept out
  p.b.recordCopy(text("homelab-selftest-new"), 4000);
  p.deliver();
  QCOMPARE(titles(p.a).size(), size_t{2});

  // an invalid pattern ignores nothing
  p.a.setIgnorePattern("(");
  QVERIFY(!p.a.ignored("("));
}

void ClipboardHistoryTests::limitKeepsPinned()
{
  QTemporaryDir dir;
  ClipboardHistory h("m2");
  QVERIFY(h.open(dir.path()));
  h.setLimit(2);
  h.recordCopy(text("pinned"), 1);
  QVERIFY(h.setPinned(ClipboardHistory::hexId(*text("pinned")), true, 2));
  h.recordCopy(text("a"), 3);
  h.recordCopy(text("b"), 4);
  h.recordCopy(text("c"), 5);
  QCOMPARE(titles(h), (std::vector<std::string>{"pinned", "c", "b"}));
}

void ClipboardHistoryTests::reopenKeepsEverything()
{
  QTemporaryDir dir;
  std::string machine;
  {
    ClipboardHistory h("m2");
    QVERIFY(h.open(dir.path()));
    h.recordCopy(text("kept"), 10);
    machine = h.machineId();
  }
  ClipboardHistory h("m2");
  QVERIFY(h.open(dir.path()));
  QCOMPARE(h.machineId(), machine);
  QCOMPARE(titles(h), (std::vector<std::string>{"kept"}));
  h.recordCopy(text("next"), 20);
  QCOMPARE(h.seen().value(QString::fromStdString(machine)).toInteger(), qint64{2});
}

void ClipboardHistoryTests::peersCatchUpOnConnect()
{
  Pair p;
  // copied on each computer while apart
  p.a.recordCopy(text("on m2"), 1000);
  p.b.recordCopy(text("on linux"), 2000);
  p.a.recordCopy(text("both"), 3000);
  p.b.recordCopy(text("both"), 4000);
  p.connect();
  QCOMPARE(titles(p.a), (std::vector<std::string>{"both", "on linux", "on m2"}));
  QCOMPARE(titles(p.b), titles(p.a));
  const auto both = p.a.entries().front();
  QCOMPARE(both.lastCopied, int64_t{4000});
  QCOMPARE(both.firstCopied, int64_t{3000});
  QCOMPARE(both.sources.size(), size_t{2});
  // small items come with their content: choosable offline
  QVERIFY(p.b.entries().back().hasContent);

  // a second connect sends nothing new
  p.connected = false;
  QVERIFY(p.a.changesSince(p.b.seen()).empty());
  QVERIFY(p.b.changesSince(p.a.seen()).empty());

  // while connected, changes go across as they happen
  p.connected = true;
  p.b.recordCopy(text("live"), 5000);
  p.deliver();
  QCOMPARE(titles(p.a).front(), std::string("live"));
}

void ClipboardHistoryTests::deleteAndPinMadeApartReachThePeer()
{
  Pair p;
  p.a.recordCopy(text("old one"), 1000);
  p.a.recordCopy(text("old two"), 2000);
  p.connect();
  QCOMPARE(titles(p.b).size(), size_t{2});

  p.connected = false;
  const auto one = ClipboardHistory::hexId(*text("old one"));
  const auto two = ClipboardHistory::hexId(*text("old two"));
  QVERIFY(p.b.remove(one, 3000));
  QVERIFY(p.a.setPinned(two, true, 3500));
  QVERIFY(p.a.setCustomTitle(two, "renamed", 3600));
  p.connect();
  QCOMPARE(titles(p.a), (std::vector<std::string>{"renamed"}));
  QCOMPARE(titles(p.b), (std::vector<std::string>{"renamed"}));
  QVERIFY(p.b.entries().front().pinned);

  // copied again after the delete: back
  p.a.recordCopy(text("old one"), 4000);
  p.deliver();
  QCOMPARE(titles(p.b), (std::vector<std::string>{"renamed", "old one"}));
}

void ClipboardHistoryTests::largeContentStaysBehind()
{
  Pair p;
  const auto big = image(64, 64, ClipboardHistory::kInlineContentBytes + 1);
  p.a.recordCopy(big, 1000);
  p.connect();
  const auto e = p.b.entries().front();
  QVERIFY(!e.hasContent);
  QVERIFY(!e.thumb.empty());
  // the item itself arrives as the current clipboard: kept from then on
  p.b.storeContent(big);
  QVERIFY(p.b.entries().front().hasContent);
}

void ClipboardHistoryTests::titlesAndThumbnails()
{
  ClipboardItem::Builder files;
  files.add("text/uri-list", "file:///home/simon/a%20b.txt\r\nfile:///tmp/c.png\r\nsmb://nas/x%20y\r\n");
  QCOMPARE(ClipboardHistory::titleFor(*files.build(0)), std::string("/home/simon/a b.txt\n/tmp/c.png\nsmb://nas/x y"));
  ClipboardItem::Builder html;
  html.add(deskflow::mime::kHtml, "<b>bold</b> text");
  QCOMPARE(ClipboardHistory::titleFor(*html.build(0)), std::string("bold text"));

  const auto thumb = ClipboardHistory::thumbnailFor(*image(1200, 900));
  QVERIFY(!thumb.empty());
  QVERIFY(thumb.size() <= ClipboardHistory::kThumbBytes);
  QImage decoded;
  QVERIFY(decoded.loadFromData(reinterpret_cast<const uchar *>(thumb.data()), static_cast<int>(thumb.size())));
  QVERIFY(std::max(decoded.width(), decoded.height()) <= ClipboardHistory::kThumbSide);
  QVERIFY(ClipboardHistory::thumbnailFor(*text("no image")).empty());
}

namespace {

//! A Maccy database with the schema of Maccy 2 (Core Data, read off a real one)
struct MaccyDatabase
{
  QTemporaryDir dir;
  QString path;
  int item = 0;

  MaccyDatabase()
  {
    path = dir.filePath(QStringLiteral("Storage.sqlite"));
    auto db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("maccy-fixture"));
    db.setDatabaseName(path);
    QVERIFY(db.open());
    QSqlQuery q(db);
    QVERIFY(q.exec(QStringLiteral(
        "CREATE TABLE ZHISTORYITEM ( Z_PK INTEGER PRIMARY KEY, Z_ENT INTEGER, Z_OPT INTEGER, ZNUMBEROFCOPIES INTEGER,"
        " ZFIRSTCOPIEDAT TIMESTAMP, ZLASTCOPIEDAT TIMESTAMP, ZAPPLICATION VARCHAR, ZPIN VARCHAR, ZTITLE VARCHAR )"
    )));
    QVERIFY(q.exec(QStringLiteral(
        "CREATE TABLE ZHISTORYITEMCONTENT ( Z_PK INTEGER PRIMARY KEY, Z_ENT INTEGER, Z_OPT INTEGER, ZITEM INTEGER,"
        " ZTYPE VARCHAR, ZVALUE BLOB )"
    )));
  }
  ~MaccyDatabase()
  {
    QSqlDatabase::database(QStringLiteral("maccy-fixture")).close();
    QSqlDatabase::removeDatabase(QStringLiteral("maccy-fixture"));
  }
  //! times are Core Data seconds (since 2001-01-01)
  void add(double first, double last, int copies, const QString &pin, std::vector<std::pair<QString, QByteArray>> contents)
  {
    ++item;
    QSqlQuery q(QSqlDatabase::database(QStringLiteral("maccy-fixture")));
    q.prepare(QStringLiteral(
        "INSERT INTO ZHISTORYITEM (Z_PK, ZNUMBEROFCOPIES, ZFIRSTCOPIEDAT, ZLASTCOPIEDAT, ZPIN, ZTITLE)"
        " VALUES (?, ?, ?, ?, ?, 'title')"
    ));
    q.addBindValue(item);
    q.addBindValue(copies);
    q.addBindValue(first);
    q.addBindValue(last);
    q.addBindValue(pin.isEmpty() ? QVariant() : QVariant(pin));
    QVERIFY(q.exec());
    for (const auto &[type, value] : contents) {
      QSqlQuery c(QSqlDatabase::database(QStringLiteral("maccy-fixture")));
      c.prepare(QStringLiteral("INSERT INTO ZHISTORYITEMCONTENT (ZITEM, ZTYPE, ZVALUE) VALUES (?, ?, ?)"));
      c.addBindValue(item);
      c.addBindValue(type);
      c.addBindValue(value);
      QVERIFY(c.exec());
    }
  }
};

QByteArray tiff()
{
  QImage img(8, 4, QImage::Format_RGB32);
  img.fill(Qt::red);
  QByteArray out;
  QBuffer buffer(&out);
  buffer.open(QIODevice::WriteOnly);
  img.save(&buffer, "TIFF");
  return out;
}

std::string mimesOf(const ClipboardHistory::Entry &e)
{
  std::string out;
  for (const auto &m : e.mimes)
    out += (out.empty() ? "" : " ") + m.mime;
  return out;
}

} // namespace

void ClipboardHistoryTests::maccyImport()
{
  MaccyDatabase maccy;
  const auto utf16 = QStringLiteral("wide\r\ntext");
  maccy.add(100, 100, 1, {}, {{"public.utf8-plain-text", "plain\r\nline"}});
  maccy.add(200, 300, 3, {}, {{"public.html", "<b>bold</b>"}, {"public.utf8-plain-text", "bold"},
                             {"org.chromium.source-url", "https://example.org"}});
  maccy.add(400, 400, 1, {}, {{"public.tiff", tiff()}});
  maccy.add(500, 500, 1, {}, {{"public.file-url", "file:///tmp/a%20b.txt"}, {"public.file-url", "file:///tmp/c.txt"},
                             {"public.utf8-plain-text", "a b.txt"}});
  maccy.add(600, 600, 1, {}, {{"public.utf8-plain-text", "hunter2"}, {"org.nspasteboard.ConcealedType", ""}});
  maccy.add(700, 700, 1, {}, {{"public.utf8-plain-text", "dictated"}, {"org.nspasteboard.TransientType", ""}});
  maccy.add(800, 800, 1, {}, {{"public.utf16-plain-text",
                              QByteArray(reinterpret_cast<const char *>(utf16.utf16()), utf16.size() * 2)}});
  maccy.add(900, 900, 2, QStringLiteral("b"), {{"public.utf8-plain-text", "pinned one"}});
  maccy.add(950, 950, 1, {}, {{"com.apple.is-remote-clipboard", "1"}}); // nothing Deskflow reads

  QTemporaryDir dir;
  ClipboardHistory h("m2");
  QVERIFY(h.open(dir.path()));
  // Qt reads TIFF through a plugin that a Linux build may lack (macOS, where
  // Maccy runs, has it); without it the TIFF item has nothing to import
  const bool tiffReadable = QImageReader::supportedImageFormats().contains("tiff");
  const int expected = tiffReadable ? 6 : 5;
  QCOMPARE(deskflow::clipboard::importMaccyHistory(maccy.path, h), expected);

  std::map<std::string, ClipboardHistory::Entry> byTitle;
  for (const auto &e : h.entries())
    byTitle[e.displayTitle()] = e;
  QCOMPARE(byTitle.size(), size_t(expected));
  QCOMPARE(h.entries().front().displayTitle(), std::string("pinned one"));
  QVERIFY(h.entries().front().pinned);

  // newlines become \n; Core Data seconds become Unix milliseconds
  const auto plain = h.entries().back();
  QCOMPARE(mimesOf(plain), std::string("text/plain;charset=utf-8"));
  QCOMPARE(h.content(plain.id)->find(deskflow::mime::kText)->data, std::string("plain\nline"));
  QCOMPARE(plain.lastCopied, int64_t{(978307200 + 100) * 1000LL});

  QVERIFY(byTitle.contains("bold"));
  QCOMPARE(byTitle["bold"].copies, 3);
  QCOMPARE(byTitle["bold"].firstCopied, int64_t{(978307200 + 200) * 1000LL});
  QVERIFY(h.content(byTitle["bold"].id)->has(deskflow::mime::kHtml));

  bool image = false;
  for (const auto &e : h.entries())
    image = image || mimesOf(e) == std::string(deskflow::mime::kPng);
  QCOMPARE(image, tiffReadable); // TIFF became PNG

  const auto files = h.content(byTitle["/tmp/a b.txt\n/tmp/c.txt"].id);
  QVERIFY(files);
  QCOMPARE(files->find("text/uri-list")->data, std::string("file:///tmp/a%20b.txt\r\nfile:///tmp/c.txt\r\n"));

  QVERIFY(byTitle.contains("wide\ntext") || byTitle.contains("wide text"));
  QVERIFY(!byTitle.contains("hunter2"));
  QVERIFY(!byTitle.contains("dictated"));
}

// Not a real test: imports a real Maccy database into a throw-away history and
// prints counts only (no content), to check an import before doing it for real.
//   DESKFLOW_MACCY_DB=<copy of Storage.sqlite> ClipboardHistoryTests maccyImportDryRun
void ClipboardHistoryTests::maccyImportDryRun()
{
  const auto path = qEnvironmentVariable("DESKFLOW_MACCY_DB");
  if (path.isEmpty())
    QSKIP("set DESKFLOW_MACCY_DB to a copy of Maccy's Storage.sqlite");
  QTemporaryDir dir;
  ClipboardHistory h("dry-run");
  QVERIFY(h.open(dir.path()));
  h.setLimit(1000);
  const int imported = deskflow::clipboard::importMaccyHistory(path, h);
  std::map<std::string, int> kinds;
  int pinned = 0;
  int empty = 0;
  for (const auto &e : h.entries()) {
    ++kinds[mimesOf(e)];
    pinned += e.pinned ? 1 : 0;
    empty += e.displayTitle().empty() ? 1 : 0;
  }
  qInfo("imported %d, entries %zu, pinned %d, without a title %d", imported, h.entries().size(), pinned, empty);
  for (const auto &[k, n] : kinds)
    qInfo("  %4d  %s", n, k.c_str());
}

QTEST_MAIN(ClipboardHistoryTests)
