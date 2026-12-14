/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "ClientProxyTests.h"

#include "../deskflow/MockEventQueue.h"
#include "deskflow/AppUtil.h"
#include "io/IStream.h"
#include "server/AppearanceOption.h"
#include "server/ClientProxy1_0.h"
#include "server/ClientProxy1_1.h"
#include "server/ClientProxy1_6.h"
#include "server/ClientProxy1_7.h"
#include "server/ClientProxy1_8.h"

#include <memory>
#include <string>
#include <vector>

#include <QByteArray>
#include <QTest>

namespace {

class TestAppUtil : public AppUtil
{
public:
  int run() override
  {
    return 0;
  }

  std::vector<std::string> getKeyboardLayoutList() override
  {
    return {"en"};
  }

  std::string getCurrentLanguageCode() override
  {
    return "en";
  }
};

class CapturingStream : public deskflow::IStream
{
public:
  QByteArray take()
  {
    auto bytes = m_buffer;
    m_buffer.clear();
    return bytes;
  }

  void write(const void *buffer, uint32_t n) override
  {
    m_buffer.append(static_cast<const char *>(buffer), n);
  }

  void close() override
  {
  }

  uint32_t read(void *, uint32_t) override
  {
    return 0;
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
    return const_cast<CapturingStream *>(this);
  }

  bool isReady() const override
  {
    return false;
  }

  uint32_t getSize() const override
  {
    return 0;
  }

private:
  QByteArray m_buffer;
};

std::unique_ptr<ClientProxy> makeProxy(int minor, deskflow::IStream *stream, IEventQueue *events)
{
  // the 1.4 and later constructors assert the server pointer is non-null but only store it
  auto *server = reinterpret_cast<Server *>(0x1);

  std::unique_ptr<ClientProxy> proxy;
  switch (minor) {
  case 0:
    proxy = std::make_unique<ClientProxy1_0>("client", stream, events);
    break;
  case 1:
    proxy = std::make_unique<ClientProxy1_1>("client", stream, events);
    break;
  case 6:
    proxy = std::make_unique<ClientProxy1_6>("client", stream, server, events);
    break;
  case 7:
    proxy = std::make_unique<ClientProxy1_7>("client", stream, server, events);
    break;
  case 8:
    proxy = std::make_unique<ClientProxy1_8>("client", stream, server, events);
    break;
  default:
    break;
  }
  return proxy;
}

struct ProxyUnderTest
{
  MockEventQueue events;
  CapturingStream *stream = new CapturingStream;
  std::unique_ptr<ClientProxy> proxy;

  explicit ProxyUnderTest(int minor) : proxy(makeProxy(minor, stream, &events))
  {
    // drop the query-info and layout-sync messages the constructors send
    stream->take();
  }
};

const KeyID kKey = 0x61;
const KeyModifierMask kMask = 0;
const KeyButton kButton = 0x1e;
const int32_t kCount = 3;
const std::string kLang = "en";

} // namespace

void ClientProxyTests::initTestCase()
{
  // the 1.8 constructor reads the keyboard layouts through AppUtil::instance()
  static TestAppUtil appUtil;
}

// These formats are frozen because shipped third-party clients parse them byte
// for byte: Synergy 1.4 through 1.14.1 negotiate 1.4 through 1.7, Barrier and
// Input Leap negotiate 1.6, and Synergy 1.14.2 onwards and Deskflow negotiate 1.8.
void ClientProxyTests::keyDown_data()
{
  QTest::addColumn<int>("minor");
  QTest::addColumn<QByteArray>("expected");

  QTest::newRow("1.0") << 0 << "DKDN" + QByteArray::fromHex("0061 0000");
  QTest::newRow("1.1") << 1 << "DKDN" + QByteArray::fromHex("0061 0000 001e");
  QTest::newRow("1.6") << 6 << "DKDN" + QByteArray::fromHex("0061 0000 001e");
  QTest::newRow("1.7") << 7 << "DKDN" + QByteArray::fromHex("0061 0000 001e");
  QTest::newRow("1.8") << 8 << "DKDL" + QByteArray::fromHex("0061 0000 001e 00000002") + "en";
}

void ClientProxyTests::keyDown()
{
  QFETCH(int, minor);
  QFETCH(QByteArray, expected);

  ProxyUnderTest test(minor);
  test.proxy->keyDown(kKey, kMask, kButton, kLang);
  QCOMPARE(test.stream->take(), expected);
}

void ClientProxyTests::keyRepeat_data()
{
  QTest::addColumn<int>("minor");
  QTest::addColumn<QByteArray>("expected");

  QTest::newRow("1.0") << 0 << "DKRP" + QByteArray::fromHex("0061 0000 0003");
  QTest::newRow("1.1") << 1 << "DKRP" + QByteArray::fromHex("0061 0000 0003 001e");
  QTest::newRow("1.6") << 6 << "DKRP" + QByteArray::fromHex("0061 0000 0003 001e");
  QTest::newRow("1.7") << 7 << "DKRP" + QByteArray::fromHex("0061 0000 0003 001e");
  QTest::newRow("1.8") << 8 << "DKRP" + QByteArray::fromHex("0061 0000 0003 001e 00000002") + "en";
}

void ClientProxyTests::keyRepeat()
{
  QFETCH(int, minor);
  QFETCH(QByteArray, expected);

  ProxyUnderTest test(minor);
  test.proxy->keyRepeat(kKey, kMask, kCount, kButton, kLang);
  QCOMPARE(test.stream->take(), expected);
}

void ClientProxyTests::keyUp_data()
{
  QTest::addColumn<int>("minor");
  QTest::addColumn<QByteArray>("expected");

  QTest::newRow("1.0") << 0 << "DKUP" + QByteArray::fromHex("0061 0000");
  QTest::newRow("1.1") << 1 << "DKUP" + QByteArray::fromHex("0061 0000 001e");
  QTest::newRow("1.6") << 6 << "DKUP" + QByteArray::fromHex("0061 0000 001e");
  QTest::newRow("1.7") << 7 << "DKUP" + QByteArray::fromHex("0061 0000 001e");
  QTest::newRow("1.8") << 8 << "DKUP" + QByteArray::fromHex("0061 0000 001e");
}

void ClientProxyTests::keyUp()
{
  QFETCH(int, minor);
  QFETCH(QByteArray, expected);

  ProxyUnderTest test(minor);
  test.proxy->keyUp(kKey, kMask, kButton);
  QCOMPARE(test.stream->take(), expected);
}

// fork: a change of the server's appearance goes to a client as one set-options
// message holding only that option. No reset-options message: that would
// restart the client's heartbeat and relative-mouse state.
void ClientProxyTests::appearanceChange_data()
{
  QTest::addColumn<int>("minor");
  QTest::addColumn<quint32>("appearance");
  QTest::addColumn<QByteArray>("expected");

  const auto light = "DSOP" + QByteArray::fromHex("00000002") + "APPR" + QByteArray::fromHex("00000001");
  const auto dark = "DSOP" + QByteArray::fromHex("00000002") + "APPR" + QByteArray::fromHex("00000002");
  QTest::newRow("1.0 dark") << 0 << quint32(kServerAppearanceDark) << dark;
  QTest::newRow("1.6 light") << 6 << quint32(kServerAppearanceLight) << light;
  QTest::newRow("1.8 light") << 8 << quint32(kServerAppearanceLight) << light;
  QTest::newRow("1.8 dark") << 8 << quint32(kServerAppearanceDark) << dark;
}

void ClientProxyTests::appearanceChange()
{
  QFETCH(int, minor);
  QFETCH(quint32, appearance);
  QFETCH(QByteArray, expected);

  ProxyUnderTest test(minor);
  QVERIFY(deskflow::server::sendAppearanceOption(*test.proxy, appearance));
  const auto bytes = test.stream->take();
  QCOMPARE(bytes, expected);
  QCOMPARE(bytes.count("DSOP"), 1);
  QVERIFY(!bytes.contains("CROP"));
}

void ClientProxyTests::appearanceChange_unknownSendsNothing()
{
  ProxyUnderTest test(8);
  QVERIFY(!deskflow::server::sendAppearanceOption(*test.proxy, kServerAppearanceUnknown));
  QVERIFY(!deskflow::server::sendAppearanceOption(*test.proxy, 3));
  QCOMPARE(test.stream->take(), QByteArray());
}

// What Server::sendOptions puts on the wire when a client connects or the
// configuration is reloaded: reset, then every option, the appearance last.
void ClientProxyTests::sendOptions_carriesAppearance_data()
{
  QTest::addColumn<quint32>("appearance");
  QTest::addColumn<bool>("share");
  QTest::addColumn<QByteArray>("expected");

  const QByteArray reset = "CROP";
  const auto relativeMoves = "MDLT" + QByteArray::fromHex("00000001");
  const auto without = reset + "DSOP" + QByteArray::fromHex("00000002") + relativeMoves;
  const auto withLight =
      reset + "DSOP" + QByteArray::fromHex("00000004") + relativeMoves + "APPR" + QByteArray::fromHex("00000001");
  const auto withDark =
      reset + "DSOP" + QByteArray::fromHex("00000004") + relativeMoves + "APPR" + QByteArray::fromHex("00000002");

  QTest::newRow("light") << quint32(kServerAppearanceLight) << true << withLight;
  QTest::newRow("dark") << quint32(kServerAppearanceDark) << true << withDark;
  QTest::newRow("unknown") << quint32(kServerAppearanceUnknown) << true << without;
  QTest::newRow("dark, not shared") << quint32(kServerAppearanceDark) << false << without;
}

void ClientProxyTests::sendOptions_carriesAppearance()
{
  QFETCH(quint32, appearance);
  QFETCH(bool, share);
  QFETCH(QByteArray, expected);

  ProxyUnderTest test(8);
  OptionsList options{kOptionRelativeMouseMoves, 1};
  deskflow::server::appendAppearanceOption(options, appearance, share);
  test.proxy->resetOptions();
  test.proxy->setOptions(options);
  QCOMPARE(test.stream->take(), expected);
}

QTEST_MAIN(ClientProxyTests)
