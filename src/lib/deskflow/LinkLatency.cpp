/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "deskflow/LinkLatency.h"

#include <algorithm>

namespace deskflow {

LinkLatencyResult LinkLatency::addSample(const LinkLatencySample &sample)
{
  const bool hadLast = m_hasLast;
  // rttcur changes on nearly every ACK; unchanged means no new measurement.
  const bool freshRtt = hadLast && sample.rttcur != m_lastRttcur;
  // Anything back from the client (an ACK or data) since the last sample.
  const bool progress = hadLast && sample.rxPackets != m_lastRxPackets;
  m_lastRttcur = sample.rttcur;
  m_lastRxPackets = sample.rxPackets;
  m_hasLast = true;

  // "Backlog time": how long data has been waiting with nothing coming back.
  // Unacked data alone is normal (mouse packets are always briefly in flight);
  // it only counts while no packet at all arrives from the client.
  if (sample.unacked <= 0) {
    m_stuck = false;
    m_backlogMs = 0;
  } else if (!m_stuck || progress) {
    m_stuck = true;
    m_stuckSinceMs = sample.timeMs;
    m_backlogMs = 0;
  } else {
    m_backlogMs = std::max<int64_t>(0, sample.timeMs - m_stuckSinceMs);
  }

  const int64_t retransStep =
      hadLast && sample.retrans >= m_lastRetrans ? static_cast<int64_t>(sample.retrans - m_lastRetrans) : 0;
  m_lastRetrans = sample.retrans;
  m_retransWindow.emplace_back(WindowEntry{sample.timeMs, retransStep});
  while (!m_retransWindow.empty() && m_retransWindow.front().timeMs < sample.timeMs - 1000) {
    m_retransWindow.pop_front();
  }
  int64_t retransDelta = 0;
  for (const auto &entry : m_retransWindow) {
    retransDelta += entry.value;
  }

  // What a key press would wait now: the newest RTT if it is fresh, else the
  // smoothed RTT (a stale rttcur would keep an old spike on screen), and never
  // less than the backlog.
  const int64_t rttNow = freshRtt ? sample.rttcur : sample.srtt;
  const int64_t instant = std::max(rttNow, m_backlogMs);

  // The display keeps the worst value of the last second so short spikes show.
  m_window.emplace_back(WindowEntry{sample.timeMs, instant});
  while (!m_window.empty() && m_window.front().timeMs < sample.timeMs - 1000) {
    m_window.pop_front();
  }
  int64_t delayMs = 0;
  for (const auto &entry : m_window) {
    delayMs = std::max(delayMs, entry.value);
  }

  LinkLatencyResult result;
  result.delayMs = delayMs;
  result.backlogMs = m_backlogMs;
  result.retransDelta = retransDelta;
  result.level =
      delayMs < 30 ? LinkLatencyLevel::Ok : (delayMs <= 100 ? LinkLatencyLevel::Slow : LinkLatencyLevel::Stall);

  // Stall episodes use the instant value, not the one-second display window,
  // so a 300 ms stall is logged as about 300 ms.
  if (!m_stallActive) {
    if (instant >= 150) {
      m_stallActive = true;
      m_stallStartMs = sample.timeMs - instant; // when the waiting began
      m_stallPeakUnacked = sample.unacked;
      m_stallPeakRtt = rttNow;
      m_lowSamples = 0;
    }
  } else {
    m_stallPeakUnacked = std::max(m_stallPeakUnacked, sample.unacked);
    m_stallPeakRtt = std::max(m_stallPeakRtt, rttNow);
    if (instant < 50) {
      if (m_lowSamples == 0) {
        m_firstLowMs = sample.timeMs;
      }
      ++m_lowSamples;
    } else {
      m_lowSamples = 0;
    }
    if (m_lowSamples >= 2) {
      m_stallActive = false;
      m_lowSamples = 0;
      result.stallJustEnded = true;
      result.endedStallDurationMs = m_firstLowMs - m_stallStartMs;
      result.endedStallPeakUnacked = m_stallPeakUnacked;
      result.endedStallPeakRtt = m_stallPeakRtt;
      m_lastStallAtSec = m_stallStartMs / 1000;
      m_lastStallMs = result.endedStallDurationMs;
    }
  }

  if (m_stallActive) {
    result.lastStallAtSec = m_stallStartMs / 1000;
    result.lastStallMs = sample.timeMs - m_stallStartMs;
  } else {
    result.lastStallAtSec = m_lastStallAtSec;
    result.lastStallMs = m_lastStallMs;
  }

  return result;
}

} // namespace deskflow
