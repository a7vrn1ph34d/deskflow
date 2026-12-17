/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "LinkLatencyTests.h"

#include "deskflow/LinkLatency.h"

#include <QString>

using deskflow::LinkCounterWindow;
using deskflow::LinkLatency;
using deskflow::LinkLatencyBin;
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

using deskflow::LinkLatencyHistory;

//! Index of the bin holding sampleMs, given the window that ends at nowMs.
static int binIndex(int64_t nowMs, int64_t sampleMs)
{
  return static_cast<int>(sampleMs / 1000 - (nowMs / 1000 - LinkLatencyHistory::kSeconds + 1));
}

// fork: the 2-minute chart history of the tray card.

void LinkLatencyTests::history_sameSecondTakesMax()
{
  const int64_t now = 200000;
  LinkLatencyHistory history;
  history.add(199000, 7, LinkLatencyLevel::Ok);
  history.add(199500, 42, LinkLatencyLevel::Slow);
  history.add(199900, 10, LinkLatencyLevel::Ok);

  const auto bins = history.bins(now);
  const auto &bin = bins[binIndex(now, 199000)];
  QCOMPARE(bin.delayMs, 42);
  QCOMPARE(static_cast<int>(bin.level), static_cast<int>(LinkLatencyLevel::Slow));
}

void LinkLatencyTests::history_twoSecondRepeatsConnect()
{
  const int64_t now = 195000;
  LinkLatencyHistory history;
  history.add(190000, 7, LinkLatencyLevel::Ok);
  history.add(192000, 7, LinkLatencyLevel::Ok);
  history.add(194000, 7, LinkLatencyLevel::Ok);

  const auto bins = history.bins(now);
  for (int64_t second = 190; second <= 194; ++second) {
    QCOMPARE(bins[binIndex(now, second * 1000)].delayMs, 7); // the 2 s repeats bridge the empty seconds
  }
  QCOMPARE(bins[binIndex(now, 195000)].delayMs, 7); // one second after the last sample
}

void LinkLatencyTests::history_fiveSecondGapHoldsWhileUp()
{
  const int64_t now = 196000;
  LinkLatencyHistory history;
  history.add(190000, 7, LinkLatencyLevel::Ok);
  history.add(195000, 9, LinkLatencyLevel::Ok);

  const auto bins = history.bins(now);
  QCOMPARE(bins[binIndex(now, 190000)].delayMs, 7);
  for (int64_t second = 191; second <= 194; ++second) {
    // an idle link reports rarely; no report means unchanged, not gone
    QCOMPARE(bins[binIndex(now, second * 1000)].delayMs, 7);
    QVERIFY(!bins[binIndex(now, second * 1000)].disconnected);
  }
  QCOMPARE(bins[binIndex(now, 195000)].delayMs, 9);
  QCOMPARE(bins[binIndex(now, 196000)].delayMs, 9);
}

void LinkLatencyTests::history_oldSamplesFallOutOfWindow()
{
  const int64_t now = 300000;
  LinkLatencyHistory history;
  history.add(100000, 5, LinkLatencyLevel::Ok); // 200 s old
  history.add(299000, 8, LinkLatencyLevel::Ok);

  const auto bins = history.bins(now);
  QCOMPARE(static_cast<int>(bins.size()), LinkLatencyHistory::kSeconds);
  for (int64_t second = 181; second <= 298; ++second) {
    QCOMPARE(bins[binIndex(now, second * 1000)].delayMs, -1); // the old sample does not leak in
  }
  QCOMPARE(bins[binIndex(now, 299000)].delayMs, 8);
  QCOMPARE(bins[binIndex(now, 300000)].delayMs, 8);
}

void LinkLatencyTests::history_tailHoldsWhileUp()
{
  const int64_t now = 203000;
  LinkLatencyHistory history;
  history.add(200000, 7, LinkLatencyLevel::Ok);

  const auto bins = history.bins(now);
  for (int64_t second = 200; second <= 203; ++second) {
    QCOMPARE(bins[binIndex(now, second * 1000)].delayMs, 7);
  }
  QVERIFY(!history.isDisconnected());
}

void LinkLatencyTests::history_disconnectBreaksLine()
{
  const int64_t now = 197000;
  LinkLatencyHistory history;
  history.add(190000, 7, LinkLatencyLevel::Ok);
  history.disconnect(192500);
  QVERIFY(history.isDisconnected());
  history.add(196200, 9, LinkLatencyLevel::Ok); // back
  QVERIFY(!history.isDisconnected());

  const auto bins = history.bins(now);
  QCOMPARE(bins[binIndex(now, 190000)].delayMs, 7);
  QCOMPARE(bins[binIndex(now, 191000)].delayMs, 7);
  for (int64_t second = 192; second <= 195; ++second) {
    const auto &bin = bins[binIndex(now, second * 1000)];
    QVERIFY(bin.disconnected);
    QCOMPARE(bin.delayMs, -1);
  }
  QCOMPARE(bins[binIndex(now, 196000)].delayMs, 9); // the sample wins in the second the link came back
  QVERIFY(!bins[binIndex(now, 196000)].disconnected);
  QCOMPARE(bins[binIndex(now, 197000)].delayMs, 9);

  const auto gap = history.lastDisconnection(now);
  QVERIFY(gap.has_value());
  QCOMPARE(gap->startMs, 192500);
  QCOMPARE(gap->endMs, 196200);
}

void LinkLatencyTests::history_disconnectedTailGrows()
{
  const int64_t now = 195000;
  LinkLatencyHistory history;
  history.add(190000, 7, LinkLatencyLevel::Ok);
  history.disconnect(191500);
  history.disconnect(193000); // already down: no second gap

  const auto bins = history.bins(now);
  QCOMPARE(bins[binIndex(now, 190000)].delayMs, 7);
  for (int64_t second = 191; second <= 195; ++second) {
    QVERIFY(bins[binIndex(now, second * 1000)].disconnected);
  }
  const auto gap = history.lastDisconnection(now);
  QVERIFY(gap.has_value());
  QCOMPARE(gap->startMs, 191500);
  QCOMPARE(gap->endMs, -1);
}

void LinkLatencyTests::history_oldDisconnectionLeavesWindow()
{
  const int64_t now = 300000;
  LinkLatencyHistory history;
  history.disconnect(100000);
  history.add(101000, 7, LinkLatencyLevel::Ok);
  history.add(299000, 8, LinkLatencyLevel::Ok);

  QVERIFY(!history.lastDisconnection(now).has_value());
  for (const auto &bin : history.bins(now)) {
    QVERIFY(!bin.disconnected);
  }
}

void LinkLatencyTests::history_timeReversalClears()
{
  const int64_t now = 200000;
  LinkLatencyHistory history;
  history.add(200000, 7, LinkLatencyLevel::Ok);
  history.add(190000, 99, LinkLatencyLevel::Stall); // time went backwards

  const auto bins = history.bins(now);
  QCOMPARE(bins[binIndex(now, 200000)].delayMs, 99); // the 7 is gone; the new sample holds up to now
  QCOMPARE(bins[binIndex(now, 190000)].delayMs, 99);
  QCOMPARE(static_cast<int>(bins[binIndex(now, 190000)].level), static_cast<int>(LinkLatencyLevel::Stall));
}

void LinkLatencyTests::history_clearEmptiesChart()
{
  LinkLatencyHistory history;
  history.add(200000, 7, LinkLatencyLevel::Ok);
  history.clear();

  const auto bins = history.bins(200000);
  for (const auto &bin : bins) {
    QCOMPARE(bin.delayMs, -1);
  }
}

void LinkLatencyTests::summary_percentilesIgnoreEmptyAndDisconnected()
{
  std::vector<LinkLatencyBin> bins(25);
  for (int i = 0; i < 20; ++i) {
    bins[i].delayMs = i + 1;
    bins[i].level = LinkLatencyLevel::Ok;
  }
  bins[20].delayMs = 1000;
  bins[20].level = LinkLatencyLevel::Stall;
  bins[21].delayMs = -1; // no data this second
  bins[22].delayMs = 99; // stale value on a disconnected second
  bins[22].disconnected = true;
  bins[23].delayMs = -1;
  bins[24].delayMs = -1;

  const auto summary = deskflow::summarizeLinkLatency(bins);
  QCOMPARE(summary.seconds, 21);
  QCOMPARE(static_cast<int>(summary.typicalMs), 11); // ceil(0.5 * 21) = 11th of 1..20,1000
  QCOMPARE(static_cast<int>(summary.p95Ms), 20);    // ceil(0.95 * 21) = 20th
  QCOMPARE(static_cast<int>(summary.worstMs), 1000);
}

void LinkLatencyTests::summary_countsStallRunsAndDisconnections()
{
  std::vector<LinkLatencyBin> bins(12);
  const int stallSeconds[] = {0, 1, 4, 5, 6}; // two runs, split by an Ok second and an empty second
  for (int i : stallSeconds) {
    bins[i].delayMs = 150;
    bins[i].level = LinkLatencyLevel::Stall;
  }
  bins[2].delayMs = 8;
  bins[2].level = LinkLatencyLevel::Ok;
  bins[7].disconnected = true;
  bins[8].disconnected = true;
  bins[9].disconnected = true;

  const auto summary = deskflow::summarizeLinkLatency(bins);
  QCOMPARE(summary.seconds, 6);
  QCOMPARE(summary.stalls, 2);
  QCOMPARE(summary.disconnections, 1);
  QCOMPARE(summary.disconnectedSeconds, 3);
}

void LinkLatencyTests::summary_emptyHasNoSeconds()
{
  const std::vector<LinkLatencyBin> bins(LinkLatencyHistory::kSeconds);
  const auto summary = deskflow::summarizeLinkLatency(bins);
  QCOMPARE(summary.seconds, 0);
  QCOMPARE(summary.typicalMs, 0);
  QCOMPARE(summary.stalls, 0);
  QCOMPARE(summary.disconnections, 0);
  QCOMPARE(summary.disconnectedSeconds, 0);
}

void LinkLatencyTests::counterWindow_sumsIncrementsAndHandlesReset()
{
  LinkCounterWindow window;
  window.add(0, 10);    // first value: no increment
  window.add(1000, 12); // +2
  window.add(2000, 12); // +0
  window.add(3000, 15); // +3
  window.add(4000, 3);  // reconnect: the counter restarted
  window.add(5000, 4);  // +1

  QCOMPARE(window.inWindow(5000), static_cast<uint64_t>(6));
  QCOMPARE(window.inWindow(124000), static_cast<uint64_t>(1)); // the +2 and +3 aged out
  QCOMPARE(window.inWindow(126000), static_cast<uint64_t>(0));

  window.clear();
  QCOMPARE(window.inWindow(5000), static_cast<uint64_t>(0));
}

void LinkLatencyTests::statusLine_retransTotalRoundTripAndOldFormat()
{
  LinkStatusLine line;
  line.clientName = "intel-macbook-pro";
  line.delayMs = 6;
  line.retransTotal = 1234567890ULL;

  const auto text = deskflow::formatLinkStatusLine(line);
  QVERIFY(text.find("retrans_total=1234567890") != std::string::npos);
  const auto parsed = deskflow::parseLinkStatusLine(text);
  QVERIFY(parsed.has_value());
  QCOMPARE(parsed->retransTotal, line.retransTotal);

  // An older core does not send the key; parsing still succeeds with a zero counter.
  const auto old = deskflow::parseLinkStatusLine(
      "DESKFLOW_LINK name=old delay=6 level=ok rtt=6 srtt=6 unacked=0 backlog=0 retrans=1 last_stall_at=0 "
      "last_stall_ms=0");
  QVERIFY(old.has_value());
  QCOMPARE(old->retransTotal, static_cast<uint64_t>(0));
}

QTEST_MAIN(LinkLatencyTests)
