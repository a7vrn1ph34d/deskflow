/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "ClipboardHubTests.h"

#include "deskflow/ClipboardHub.h"

#include <string>
#include <vector>

namespace {

ClipboardItemPtr text(const std::string &t, uint32_t flags = 0)
{
  ClipboardItem::Builder b;
  b.add(deskflow::mime::kText, t);
  return b.build(flags);
}

struct Sink
{
  std::vector<ClipboardItemPtr> items;
  std::vector<bool> urgent;
  ClipboardHub::Send send()
  {
    return [this](ClipboardItemPtr item, bool u) {
      items.push_back(std::move(item));
      urgent.push_back(u);
    };
  }
};

int peerA = 0;
int peerB = 0;

} // namespace

void ClipboardHubTests::initTestCase()
{
  m_log.setFilter(LogLevel::Level::Info);
}

void ClipboardHubTests::localItemGoesToEveryPeer()
{
  ClipboardHub hub("test");
  std::vector<ClipboardItemPtr> written;
  hub.setLocalWriter([&](ClipboardItemPtr item) { written.push_back(item); });
  Sink a, b;
  hub.addPeer(&peerA, a.send());
  hub.addPeer(&peerB, b.send());

  hub.onLocalItem(text("hello"));
  QCOMPARE(a.items.size(), size_t{1});
  QCOMPARE(b.items.size(), size_t{1});
  QVERIFY(written.empty()); // already in this computer's clipboard
  QCOMPARE(hub.current(), a.items[0]);

  hub.removePeer(&peerB);
  hub.onLocalItem(text("again"));
  QCOMPARE(a.items.size(), size_t{2});
  QCOMPARE(b.items.size(), size_t{1});
}

void ClipboardHubTests::peerItemIsWrittenLocallyAndForwarded()
{
  ClipboardHub hub("test");
  std::vector<ClipboardItemPtr> written;
  hub.setLocalWriter([&](ClipboardItemPtr item) { written.push_back(item); });
  Sink a, b;
  hub.addPeer(&peerA, a.send());
  hub.addPeer(&peerB, b.send());

  hub.onPeerItem(&peerA, text("from a"));
  QCOMPARE(written.size(), size_t{1});
  QVERIFY(a.items.empty()); // not back to where it came from
  QCOMPARE(b.items.size(), size_t{1});
}

void ClipboardHubTests::repeatsAndEchoesAreDropped()
{
  ClipboardHub hub("test");
  std::vector<ClipboardItemPtr> written;
  hub.setLocalWriter([&](ClipboardItemPtr item) { written.push_back(item); });
  Sink a;
  hub.addPeer(&peerA, a.send());

  hub.onPeerItem(&peerA, text("x"));
  // the computer reports the clipboard it was just given (other flags): an echo
  hub.onLocalItem(text("x", ClipboardItem::kTransient));
  QVERIFY(a.items.empty());
  hub.onPeerItem(&peerA, text("x"));
  QCOMPARE(written.size(), size_t{1});

  hub.onLocalItem(text("y"));
  hub.onLocalItem(text("y"));
  QCOMPARE(a.items.size(), size_t{1});
}

void ClipboardHubTests::oversizedItemKeepsText()
{
  ClipboardHub hub("test");
  hub.setMaxBytes(1000);
  Sink a;
  hub.addPeer(&peerA, a.send());

  ClipboardItem::Builder big;
  big.add(deskflow::mime::kPng, std::string(5000, 'p')).add(deskflow::mime::kText, "caption");
  hub.onLocalItem(big.build(0));
  QCOMPARE(a.items.size(), size_t{1});
  QVERIFY(!a.items[0]->has(deskflow::mime::kPng));
  QVERIFY(a.items[0]->has(deskflow::mime::kText));

  ClipboardItem::Builder imageOnly;
  imageOnly.add(deskflow::mime::kPng, std::string(5000, 'q'));
  hub.onLocalItem(imageOnly.build(0));
  QCOMPARE(a.items.size(), size_t{1}); // nothing left to share
}

void ClipboardHubTests::newPeerGetsCurrentItem()
{
  ClipboardHub hub("test");
  hub.onLocalItem(text("before you came"));
  Sink a;
  hub.addPeer(&peerA, a.send());
  hub.sendCurrentTo(&peerA);
  QCOMPARE(a.items.size(), size_t{1});
  QCOMPARE(std::string(a.items[0]->find(deskflow::mime::kText)->data), std::string("before you came"));
}

void ClipboardHubTests::pasteItemIsUrgent()
{
  ClipboardHub hub("test");
  Sink a;
  hub.addPeer(&peerA, a.send());
  hub.onLocalItem(text("normal"));
  hub.onLocalItem(text("dictated", ClipboardItem::kPaste));
  QCOMPARE(a.urgent, (std::vector<bool>{false, true}));
}

void ClipboardHubTests::onConnectKeepsTheNewerItem()
{
  ClipboardHub hub("test");
  std::vector<ClipboardItemPtr> written;
  hub.setLocalWriter([&](ClipboardItemPtr item) { written.push_back(item); });
  hub.onLocalItem(text("copied here while apart")->withCopiedAt(2000));
  Sink a;
  hub.addPeer(&peerA, a.send());

  // what we send as the connection comes up is marked
  hub.sendCurrentTo(&peerA);
  QCOMPARE(a.items.size(), size_t{1});
  QVERIFY(a.items[0]->flags() & ClipboardItem::kOnConnect);
  QCOMPARE(a.items[0]->copiedAtMs(), int64_t{2000});

  // the peer's older item is ignored: neither written nor forwarded
  hub.onPeerItem(&peerA, text("older over there", ClipboardItem::kOnConnect)->withCopiedAt(1000));
  QVERIFY(written.empty());
  QCOMPARE(std::string(hub.current()->find(deskflow::mime::kText)->data), std::string("copied here while apart"));

  // same millisecond: ours stays unless the peer wins ties
  hub.onPeerItem(&peerA, text("same time", ClipboardItem::kOnConnect)->withCopiedAt(2000));
  QVERIFY(written.empty());
  hub.setPeerWinsTie(true);
  hub.onPeerItem(&peerA, text("same time", ClipboardItem::kOnConnect)->withCopiedAt(2000));
  QCOMPARE(written.size(), size_t{1});

  // a newer one is taken, without the wire-only flag
  hub.onPeerItem(&peerA, text("newer over there", ClipboardItem::kOnConnect)->withCopiedAt(3000));
  QCOMPARE(written.size(), size_t{2});
  QCOMPARE(std::string(hub.current()->find(deskflow::mime::kText)->data), std::string("newer over there"));
  QCOMPARE(hub.current()->flags() & ClipboardItem::kOnConnect, uint32_t{0});

  // an ordinary item (a copy made after connecting) always wins
  hub.onPeerItem(&peerA, text("ordinary")->withCopiedAt(1));
  QCOMPARE(written.size(), size_t{3});
}

void ClipboardHubTests::recorderSeesAcceptedItems()
{
  ClipboardHub hub("test");
  std::vector<std::pair<ClipboardItemPtr, ClipboardHub::PeerId>> recorded;
  hub.setRecorder([&](const ClipboardItemPtr &item, ClipboardHub::PeerId from) { recorded.emplace_back(item, from); });
  Sink a;
  hub.addPeer(&peerA, a.send());
  hub.onLocalItem(text("one"));
  hub.onLocalItem(text("one"));
  hub.onPeerItem(&peerA, text("two"));
  QCOMPARE(recorded.size(), size_t{2});
  QVERIFY(recorded[0].second == nullptr);
  QVERIFY(recorded[1].second == &peerA);
}

void ClipboardHubTests::localTransientItemStaysHere()
{
  ClipboardHub hub("test");
  int recorded = 0;
  hub.setRecorder([&](const ClipboardItemPtr &, ClipboardHub::PeerId) { ++recorded; });
  Sink a;
  hub.addPeer(&peerA, a.send());

  hub.onLocalItem(text("original"));
  const auto original = hub.current();
  hub.onLocalItem(text("dictated", ClipboardItem::kTransient));
  QCOMPARE(a.items.size(), size_t{1});
  QCOMPARE(recorded, 1);
  QCOMPARE(hub.current(), original);

  // the original put back afterwards is not sent again
  hub.onLocalItem(text("original"));
  QCOMPARE(a.items.size(), size_t{1});
}

QTEST_MAIN(ClipboardHubTests)
