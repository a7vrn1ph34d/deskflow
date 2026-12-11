/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "ClipboardSyncTests.h"

#include "deskflow/Clipboard.h"
#include "deskflow/ClipboardSync.h"
#include "deskflow/ProtocolTypes.h"
#include "deskflow/ProtocolUtil.h"
#include "io/IStream.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <string>
#include <vector>

namespace {

//! One direction of a connection: what one end writes, the other end reads
struct Pipe
{
  std::string bytes;
  size_t readPos = 0;
  size_t pending() const
  {
    return bytes.size() - readPos;
  }
};

class EndStream : public deskflow::IStream
{
public:
  EndStream(Pipe &in, Pipe &out) : m_in(in), m_out(out)
  {
  }
  void close() override
  {
  }
  uint32_t read(void *buffer, uint32_t n) override
  {
    const size_t take = std::min<size_t>(n, m_in.pending());
    if (buffer != nullptr && take != 0)
      std::memcpy(buffer, m_in.bytes.data() + m_in.readPos, take);
    m_in.readPos += take;
    return static_cast<uint32_t>(take);
  }
  void write(const void *buffer, uint32_t n) override
  {
    m_out.bytes.append(static_cast<const char *>(buffer), n);
  }
  void flush() override
  {
  }
  void shutdownInput() override
  {
  }
  void shutdownOutput() override
  {
  }
  void *getEventTarget() const override
  {
    return const_cast<EndStream *>(this);
  }
  bool isReady() const override
  {
    return m_in.pending() != 0;
  }
  uint32_t getSize() const override
  {
    return static_cast<uint32_t>(m_in.pending());
  }

private:
  Pipe &m_in;
  Pipe &m_out;
};

struct Connection
{
  Pipe aToB;
  Pipe bToA;
  EndStream aStream{bToA, aToB};
  EndStream bStream{aToB, bToA};
  ClipboardSync a{&aStream, "b"};
  ClipboardSync b{&bStream, "a"};
  std::vector<ClipboardItemPtr> receivedByB;
  std::vector<ClipboardItemPtr> receivedByA;

  Connection()
  {
    b.setItemHandler([this](ClipboardItemPtr item) { receivedByB.push_back(std::move(item)); });
    a.setItemHandler([this](ClipboardItemPtr item) { receivedByA.push_back(std::move(item)); });
  }

  //! let \p sync handle every whole message waiting in \p stream
  static void drain(ClipboardSync &sync, EndStream &stream)
  {
    uint8_t code[4];
    while (stream.getSize() >= 4) {
      stream.read(code, 4);
      QVERIFY(sync.handleMessage(code));
    }
  }

  //! exchange messages until nothing is left
  void settle()
  {
    while (aToB.pending() != 0 || bToA.pending() != 0) {
      drain(b, bStream);
      drain(a, aStream);
    }
  }
};

ClipboardItemPtr makeItem(size_t pngBytes, const std::string &text)
{
  ClipboardItem::Builder builder;
  if (pngBytes != 0) {
    std::string png(pngBytes, '\0');
    for (size_t i = 0; i < pngBytes; ++i)
      png[i] = static_cast<char>((i * 31 + 7) & 0xff);
    builder.add(deskflow::mime::kPng, png);
  }
  builder.add(deskflow::mime::kText, text);
  return builder.build(0);
}

} // namespace

void ClipboardSyncTests::initTestCase()
{
  m_log.setFilter(LogLevel::Level::Info);
}

void ClipboardSyncTests::windowLimitsBytesInFlight()
{
  Connection c;
  const auto item = makeItem(600 * 1024, "hello");
  c.a.send(item);
  // before any acknowledgement: offer + at most one window of data (+ headers)
  QVERIFY(c.aToB.pending() <= ClipboardSync::kWindowBytes + 1024);
  QVERIFY(c.aToB.pending() >= ClipboardSync::kWindowBytes);

  c.settle();
  QCOMPARE(c.receivedByB.size(), size_t{1});
  QCOMPARE(c.receivedByB[0]->serialize(), item->serialize());
  QCOMPARE(c.receivedByB[0]->hash(), item->hash());
}

void ClipboardSyncTests::newerItemCancelsOlder()
{
  Connection c;
  const auto first = makeItem(300 * 1024, "first");
  const auto second = makeItem(1000, "second");
  c.a.send(first);
  // the receiver sees part of the first item, then the second replaces it
  Connection::drain(c.b, c.bStream);
  c.a.send(second);
  c.settle();
  QCOMPARE(c.receivedByB.size(), size_t{1});
  QCOMPARE(c.receivedByB[0]->serialize(), second->serialize());
}

void ClipboardSyncTests::unchangedItemIsNotResent()
{
  Connection c;
  const auto item = makeItem(0, "same");
  c.a.send(item);
  c.settle();
  const auto written = c.aToB.bytes.size();
  c.a.send(makeItem(0, "same"));
  QCOMPARE(c.aToB.bytes.size(), written);
  QCOMPARE(c.receivedByB.size(), size_t{1});
}

void ClipboardSyncTests::urgentItemIsWrittenAtOnce()
{
  Connection c;
  const auto item = makeItem(100 * 1024, "paste me");
  c.a.send(item, true);
  QVERIFY(c.aToB.pending() >= item->size());
  // everything arrives without any acknowledgement reaching the sender
  Connection::drain(c.b, c.bStream);
  QCOMPARE(c.receivedByB.size(), size_t{1});
  QCOMPARE(c.receivedByB[0]->serialize(), item->serialize());
}

void ClipboardSyncTests::echoOfReceivedItemIsNotSentBack()
{
  Connection c;
  const auto item = makeItem(10, "from a");
  c.a.send(item);
  c.settle();
  const auto written = c.bToA.bytes.size();
  // b's computer reports the clipboard it was just given: not sent back
  c.b.send(ClipboardItem::parse(item->serialize(), 0));
  QCOMPARE(c.bToA.bytes.size(), written);
  QCOMPARE(c.receivedByA.size(), size_t{0});
}

void ClipboardSyncTests::itemRoundTripsByMime()
{
  ClipboardItem::Builder builder;
  builder.add(deskflow::mime::kHtml, "<b>hi</b>").add(deskflow::mime::kText, std::string("a\0b", 3));
  const auto item = builder.build(ClipboardItem::kConcealed);
  QVERIFY(item != nullptr);
  QCOMPARE(item->reps().size(), size_t{2});
  QCOMPARE(std::string(item->reps()[0].mime), std::string(deskflow::mime::kHtml));
  QCOMPARE(std::string(item->find(deskflow::mime::kText)->data), std::string("a\0b", 3));
  QVERIFY(!item->has(deskflow::mime::kPng));

  const auto copy = ClipboardItem::parse(item->serialize(), 0);
  QVERIFY(copy != nullptr);
  QCOMPARE(copy->hash(), item->hash()); // flags are not part of the content
  QCOMPARE(copy->flags(), uint32_t{0});
  QCOMPARE(item->withFlags(0)->hash(), item->hash());

  QVERIFY(ClipboardItem::parse(item->serialize().substr(0, item->size() - 1), 0) == nullptr);
  QVERIFY(ClipboardItem::parse(item->serialize() + "x", 0) == nullptr);
  QVERIFY(ClipboardItem::parse(std::string(4, '\0'), 0) == nullptr);
  QVERIFY(ClipboardItem::Builder().build(0) == nullptr);
}

void ClipboardSyncTests::fitWithinDropsLargestNonText()
{
  ClipboardItem::Builder builder;
  builder.add(deskflow::mime::kPng, std::string(5000, 'p'))
      .add(deskflow::mime::kJpeg, std::string(3000, 'j'))
      .add(deskflow::mime::kText, std::string(100, 't'));
  const auto item = builder.build(ClipboardItem::kTransient);

  QCOMPARE(ClipboardItem::fitWithin(item, 0), item);
  QCOMPARE(ClipboardItem::fitWithin(item, item->size()), item);

  std::string dropped;
  auto fitted = ClipboardItem::fitWithin(item, 4000, &dropped);
  QVERIFY(fitted != nullptr);
  QVERIFY(!fitted->has(deskflow::mime::kPng));
  QVERIFY(fitted->has(deskflow::mime::kJpeg));
  QVERIFY(fitted->has(deskflow::mime::kText));
  QCOMPARE(fitted->flags(), item->flags());
  QVERIFY(dropped.find("image/png") != std::string::npos);

  fitted = ClipboardItem::fitWithin(item, 500);
  QCOMPARE(fitted->reps().size(), size_t{1});
  QVERIFY(fitted->has(deskflow::mime::kText));

  QVERIFY(ClipboardItem::fitWithin(item, 50) == nullptr); // even the text is too big
}

void ClipboardSyncTests::legacyConversion()
{
  Clipboard legacy;
  legacy.open(0);
  legacy.empty();
  legacy.add(IClipboard::Format::Text, "plain");
  legacy.add(IClipboard::Format::HTML, "<i>rich</i>");
  // minimal 1x1 24 bpp DIB: 40-byte BITMAPINFOHEADER + one padded pixel
  std::string dib(40, '\0');
  dib[0] = 40;
  dib += std::string("\x01\x02\x03\x00", 4);
  legacy.add(IClipboard::Format::Bitmap, dib);
  legacy.close();

  const auto item = ClipboardItem::fromLegacy(legacy);
  QVERIFY(item != nullptr);
  QCOMPARE(std::string(item->find(deskflow::mime::kText)->data), std::string("plain"));
  QCOMPARE(std::string(item->find(deskflow::mime::kHtml)->data), std::string("<i>rich</i>"));
  const auto *bmp = item->find(deskflow::mime::kBmp);
  QVERIFY(bmp != nullptr);
  QCOMPARE(std::string(bmp->data.substr(0, 2)), std::string("BM"));
  QCOMPARE(bmp->data.size(), dib.size() + 14);

  Clipboard back;
  item->toLegacy(back);
  back.open(0);
  QCOMPARE(back.get(IClipboard::Format::Text), std::string("plain"));
  QCOMPARE(back.get(IClipboard::Format::HTML), std::string("<i>rich</i>"));
  QCOMPARE(back.get(IClipboard::Format::Bitmap), dib);
  back.close();
}

void ClipboardSyncTests::messagesAreSkippedWhenSyncIsOff()
{
  // an older fork build (version 2) streams an item on the input connection
  // although this end keeps the old protocol there: every message is read
  // off whole, the bytes after it stay
  Connection c;
  const std::string hash(32, 'h');
  const std::string chunk(16384, 'c');
  ProtocolUtil::writef(&c.aStream, kMsgDClipboardOfferV2, 1u, 0u, 20000u, &hash);
  ProtocolUtil::writef(
      &c.aStream, kMsgDClipboardChunk, 1u, static_cast<uint32_t>(chunk.size()),
      reinterpret_cast<const uint8_t *>(chunk.data())
  );
  ProtocolUtil::writef(&c.aStream, kMsgDClipboardCancel, 1u);
  ProtocolUtil::writef(&c.aStream, kMsgDClipboardAck, 1u, 16384u);
  c.aToB.bytes.append("NEXT"); // stands in for whatever the peer sends next
  uint8_t code[4];
  int skipped = 0;
  while (c.bStream.getSize() > 4) {
    c.bStream.read(code, 4);
    QVERIFY(ClipboardSync::skipMessage(&c.bStream, code));
    ++skipped;
  }
  QCOMPARE(skipped, 4);
  c.bStream.read(code, 4);
  QCOMPARE(std::string(reinterpret_cast<char *>(code), 4), std::string("NEXT"));
  QVERIFY(c.receivedByB.empty());

  const uint8_t other[4] = {'D', 'M', 'M', 'V'};
  QVERIFY(!ClipboardSync::skipMessage(&c.bStream, other));
}

void ClipboardSyncTests::copyTimeTravelsWithTheItem()
{
  const auto before = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::system_clock::now().time_since_epoch()
  )
                          .count();
  const auto built = makeItem(0, "when");
  QVERIFY(built->copiedAtMs() >= before);
  QCOMPARE(built->withFlags(ClipboardItem::kPaste)->copiedAtMs(), built->copiedAtMs());
  QCOMPARE(ClipboardItem::fitWithin(makeItem(50000, "fit")->withCopiedAt(42), 1000)->copiedAtMs(), int64_t{42});
  QCOMPARE(ClipboardItem::parse(built->serialize(), 0)->copiedAtMs(), int64_t{0}); // unknown

  // a time past 32 bits, so both halves of the offer field are checked
  const int64_t copiedAt = 0x1'8765'4321LL;
  Connection c;
  c.a.send(makeItem(30000, "timed")->withCopiedAt(copiedAt));
  c.settle();
  QCOMPARE(c.receivedByB.size(), size_t{1});
  QCOMPARE(c.receivedByB[0]->copiedAtMs(), copiedAt);
}

QTEST_MAIN(ClipboardSyncTests)
