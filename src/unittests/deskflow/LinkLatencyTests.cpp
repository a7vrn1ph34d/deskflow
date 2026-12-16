/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "LinkLatencyTests.h"

#include "deskflow/LinkLatency.h"

#include <QString>

using deskflow::LinkLatency;
using deskflow::LinkLatencyLevel;
using deskflow::LinkLatencySample;
using deskflow::LinkStatusLine;

// Samples are {timeMs, rttcur, srtt, unacked, retrans, rxPackets}.

void LinkLatencyTests::backlog_onlyWhileNothingComesBack()
{
  LinkLatency latency;
  auto result = latency.addSample(LinkLatencySample{0, 5, 5, 0, 0, 10});
  QCOMPARE(result.backlogMs, 0);

  result = latency.addSample(LinkLatencySample{250, 6, 5, 100, 0, 12});
  QCOMPARE(result.backlogMs, 0); // data in flight: the clock starts here

  result = latency.addSample(LinkLatencySample{500, 7, 5, 100, 0, 14});
  QCOMPARE(result.backlogMs, 0); // ACKs keep arriving: a busy but healthy link

  result = latency.addSample(LinkLatencySample{750, 7, 5, 100, 0, 14});
  QCOMPARE(result.backlogMs, 250); // nothing came back for 250 ms
  result = latency.addSample(LinkLatencySample{1000, 7, 5, 100, 0, 14});
  QCOMPARE(result.backlogMs, 500);
  QCOMPARE(result.delayMs, 500);

  result = latency.addSample(LinkLatencySample{1250, 9, 6, 0, 0, 15});
  QCOMPARE(result.backlogMs, 0); // all acknowledged
  result = latency.addSample(LinkLatencySample{1500, 9, 6, 40, 0, 15});
  QCOMPARE(result.backlogMs, 0); // a new wait starts from zero
}

void LinkLatencyTests::window_oneSecondMax()
{
  LinkLatency latency;
  auto result = latency.addSample(LinkLatencySample{0, 200, 200, 0, 0, 0});
  QCOMPARE(result.delayMs, 200);
  result = latency.addSample(LinkLatencySample{500, 10, 10, 0, 0, 1});
  QCOMPARE(result.delayMs, 200);
  result = latency.addSample(LinkLatencySample{1000, 11, 10, 0, 0, 2});
  QCOMPARE(result.delayMs, 200); // still inside the last second
  result = latency.addSample(LinkLatencySample{1001, 12, 10, 0, 0, 3});
  QCOMPARE(result.delayMs, 12); // the spike has fallen out of the window
}

void LinkLatencyTests::staleRtt_fallsBackToSmoothed()
{
  LinkLatency latency;
  latency.addSample(LinkLatencySample{0, 10, 10, 0, 0, 1});
  auto result = latency.addSample(LinkLatencySample{250, 300, 46, 0, 0, 2});
  QCOMPARE(result.delayMs, 300); // a fresh slow measurement shows at once
  latency.addSample(LinkLatencySample{500, 300, 46, 0, 0, 2});
  result = latency.addSample(LinkLatencySample{1300, 300, 46, 0, 0, 2});
  QCOMPARE(result.delayMs, 46); // no new measurement: the old 300 does not stay up
  QCOMPARE(static_cast<int>(result.level), static_cast<int>(LinkLatencyLevel::Slow));
}

void LinkLatencyTests::level_boundaries()
{
  const auto levelFor = [](int64_t delay) {
    LinkLatency latency;
    return latency.addSample(LinkLatencySample{0, delay, delay, 0, 0, 0}).level;
  };

  QCOMPARE(static_cast<int>(levelFor(29)), static_cast<int>(LinkLatencyLevel::Ok));
  QCOMPARE(static_cast<int>(levelFor(30)), static_cast<int>(LinkLatencyLevel::Slow));
  QCOMPARE(static_cast<int>(levelFor(100)), static_cast<int>(LinkLatencyLevel::Slow));
  QCOMPARE(static_cast<int>(levelFor(101)), static_cast<int>(LinkLatencyLevel::Stall));
}

void LinkLatencyTests::stall_measuredFromWaitStartToFirstLowSample()
{
  LinkLatency latency;
  latency.addSample(LinkLatencySample{0, 5, 5, 0, 0, 10});
  auto result = latency.addSample(LinkLatencySample{250, 5, 5, 200, 0, 10}); // the wait starts
  QCOMPARE(result.lastStallAtSec, 0);
  QCOMPARE(result.lastStallMs, 0);

  result = latency.addSample(LinkLatencySample{500, 5, 5, 300, 0, 10}); // 250 ms with nothing back
  QVERIFY(!result.stallJustEnded);
  QCOMPARE(result.lastStallMs, 250); // the stall in progress, counted from 250

  latency.addSample(LinkLatencySample{750, 5, 5, 400, 1, 10});
  result = latency.addSample(LinkLatencySample{1000, 320, 40, 0, 1, 13}); // released; the RTT shows it
  QVERIFY(!result.stallJustEnded);

  result = latency.addSample(LinkLatencySample{1250, 320, 40, 0, 1, 13});
  QVERIFY(!result.stallJustEnded); // only one low sample so far

  result = latency.addSample(LinkLatencySample{1500, 320, 40, 0, 1, 13});
  QVERIFY(result.stallJustEnded);
  QCOMPARE(result.endedStallDurationMs, 1000); // 250 .. 1250, not padded by the display window
  QCOMPARE(result.endedStallPeakUnacked, 400);
  QCOMPARE(result.endedStallPeakRtt, 320);
  QCOMPARE(result.lastStallAtSec, 0);
  QCOMPARE(result.lastStallMs, 1000);

  result = latency.addSample(LinkLatencySample{1750, 8, 38, 0, 1, 14});
  QVERIFY(!result.stallJustEnded); // no duplicate end event
  QCOMPARE(result.lastStallMs, 1000);
}

void LinkLatencyTests::retransmits_countedOverLastSecond()
{
  LinkLatency latency;
  latency.addSample(LinkLatencySample{0, 5, 5, 0, 7, 1});
  auto result = latency.addSample(LinkLatencySample{250, 5, 5, 0, 9, 2});
  QCOMPARE(result.retransDelta, 2);
  result = latency.addSample(LinkLatencySample{500, 5, 5, 0, 10, 3});
  QCOMPARE(result.retransDelta, 3);
  result = latency.addSample(LinkLatencySample{1500, 5, 5, 0, 10, 4});
  QCOMPARE(result.retransDelta, 1); // the +2 at 250 ms is over a second old
}

void LinkLatencyTests::statusLine_roundTripWithSpacedName()
{
  LinkStatusLine line;
  line.clientName = "Linux Laptop (dev) %1";
  line.delayMs = 87;
  line.level = LinkLatencyLevel::Slow;
  line.rttcur = 87;
  line.srtt = 42;
  line.unacked = 1234;
  line.backlogMs = 65;
  line.retransDelta = 3;
  line.lastStallAtSec = 1765874529;
  line.lastStallMs = 2100;

  const auto text = deskflow::formatLinkStatusLine(line);
  QVERIFY(text.starts_with("DESKFLOW_LINK "));
  QVERIFY(text.find("Linux Laptop") == std::string::npos); // the name is escaped as one token

  const auto parsed = deskflow::parseLinkStatusLine(text);
  QVERIFY(parsed.has_value());
  QCOMPARE(QString::fromStdString(parsed->clientName), QString::fromStdString(line.clientName));
  QCOMPARE(parsed->delayMs, line.delayMs);
  QCOMPARE(static_cast<int>(parsed->level), static_cast<int>(line.level));
  QCOMPARE(parsed->rttcur, line.rttcur);
  QCOMPARE(parsed->srtt, line.srtt);
  QCOMPARE(parsed->unacked, line.unacked);
  QCOMPARE(parsed->backlogMs, line.backlogMs);
  QCOMPARE(parsed->retransDelta, line.retransDelta);
  QCOMPARE(parsed->lastStallAtSec, line.lastStallAtSec);
  QCOMPARE(parsed->lastStallMs, line.lastStallMs);
}

void LinkLatencyTests::statusLine_rejectsOtherLines()
{
  QVERIFY(!deskflow::parseLinkStatusLine("OSX Notification: hello|world").has_value());
  QVERIFY(!deskflow::parseLinkStatusLine("DESKFLOW_LINK name=test delay=bogus").has_value());
}

QTEST_MAIN(LinkLatencyTests)
