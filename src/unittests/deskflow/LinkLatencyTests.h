/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <QTest>

class LinkLatencyTests : public QObject
{
  Q_OBJECT

private Q_SLOTS:
  void backlog_onlyWhileNothingComesBack();
  void window_oneSecondMax();
  void staleRtt_fallsBackToSmoothed();
  void level_boundaries();
  void stall_measuredFromWaitStartToFirstLowSample();
  void retransmits_countedOverLastSecond();
  void statusLine_roundTripWithSpacedName();
  void statusLine_rejectsOtherLines();
  void summary_percentilesIgnoreEmptyAndDisconnected();
  void summary_countsStallRunsAndDisconnections();
  void summary_emptyHasNoSeconds();
  void counterWindow_sumsIncrementsAndHandlesReset();
  void statusLine_retransTotalRoundTripAndOldFormat();
  void history_sameSecondTakesMax();
  void history_twoSecondRepeatsConnect();
  void history_fiveSecondGapHoldsWhileUp();
  void history_oldSamplesFallOutOfWindow();
  void history_tailHoldsWhileUp();
  void history_disconnectBreaksLine();
  void history_disconnectedTailGrows();
  void history_oldDisconnectionLeavesWindow();
  void history_timeReversalClears();
  void history_clearEmptiesChart();
};
