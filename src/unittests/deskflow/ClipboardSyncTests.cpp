/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "ClipboardSyncTests.h"

#include "deskflow/Clipboard.h"
#include "deskflow/ClipboardSync.h"
#include "io/IStream.h"

#include <algorithm>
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
  Clipboard c;
  c.open(0);
  c.empty();
  c.add(IClipboard::Format::Text, text);
  if (pngBytes != 0) {
    std::string png(pngBytes, '\0');
    for (size_t i = 0; i < pngBytes; ++i)
      png[i] = static_cast<char>((i * 31 + 7) & 0xff);
    c.add(IClipboard::Format::PNG, png);
  }
  c.close();
  return ClipboardItem::fromClipboard(c, 0);
}

} // namespace

void ClipboardSyncTests::initTestCase()
{
  m_log.setFilter(LogLevel::Level::Info);
}

void ClipboardSyncTests::windowLimitsBytesInFlight()
{
  Connection c;
  const auto item = makeItem(200 * 1024, "hello");
  c.a.send(item);
  // before any acknowledgement: offer + at most one window of data (+ headers)
  QVERIFY(c.aToB.pending() <= ClipboardSync::kWindowBytes + 1024);
  QVERIFY(c.aToB.pending() >= ClipboardSync::kWindowBytes);

  c.settle();
  QCOMPARE(c.receivedByB.size(), size_t{1});
  QCOMPARE(c.receivedByB[0]->data, item->data);
  QCOMPARE(c.receivedByB[0]->hash, item->hash);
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
  QCOMPARE(c.receivedByB[0]->data, second->data);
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
  QVERIFY(c.aToB.pending() >= item->data.size());
  // everything arrives without any acknowledgement reaching the sender
  Connection::drain(c.b, c.bStream);
  QCOMPARE(c.receivedByB.size(), size_t{1});
  QCOMPARE(c.receivedByB[0]->data, item->data);
}

void ClipboardSyncTests::echoOfReceivedItemIsNotSentBack()
{
  Connection c;
  const auto item = makeItem(10, "from a");
  c.a.send(item);
  c.settle();
  const auto written = c.bToA.bytes.size();
  // b's computer reports the clipboard it was just given: not sent back
  c.b.send(ClipboardItem::make(item->data, 0));
  QCOMPARE(c.bToA.bytes.size(), written);
  QCOMPARE(c.receivedByA.size(), size_t{0});
}

QTEST_MAIN(ClipboardSyncTests)
