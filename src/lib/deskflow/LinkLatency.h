/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "deskflow/OptionTypes.h"

#include <algorithm>
#include <charconv>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

namespace deskflow {

enum class LinkLatencyLevel : uint8_t
{
  Ok,
  Slow,
  Stall
};

//! One kernel sample. Times are Unix time in milliseconds; the counters are cumulative.
struct LinkLatencySample
{
  int64_t timeMs = 0;
  int64_t rttcur = 0;
  int64_t srtt = 0;
  int64_t unacked = 0;
  uint64_t retrans = 0;
  //! Packets received from the client (ACKs included); it moving means the link is not stuck.
  uint64_t rxPackets = 0;
};

struct LinkLatencyResult
{
  int64_t delayMs = 0;
  int64_t backlogMs = 0;
  int64_t retransDelta = 0;
  LinkLatencyLevel level = LinkLatencyLevel::Ok;

  // The active stall, or (once it has ended) the last completed stall.
  // lastStallAtSec is 0 until a stall has been seen.
  int64_t lastStallAtSec = 0;
  int64_t lastStallMs = 0;

  // Set on the sample that ends a stall. The caller decides whether the
  // completed stall is long enough to log.
  bool stallJustEnded = false;
  int64_t endedStallDurationMs = 0;
  int64_t endedStallPeakUnacked = 0;
  int64_t endedStallPeakRtt = 0;
};

//! Pure link-latency calculation: no sockets, no timers, no logging.
class LinkLatency
{
public:
  LinkLatencyResult addSample(const LinkLatencySample &sample);

private:
  struct WindowEntry
  {
    int64_t timeMs;
    int64_t value;
  };

  std::deque<WindowEntry> m_window;
  //! Retransmit deltas over the last second (for the menu's "in the last second").
  std::deque<WindowEntry> m_retransWindow;
  bool m_hasLast = false;
  int64_t m_lastRttcur = 0;
  uint64_t m_lastRetrans = 0;
  uint64_t m_lastRxPackets = 0;

  bool m_stuck = false;
  int64_t m_stuckSinceMs = 0;
  int64_t m_backlogMs = 0;

  bool m_stallActive = false;
  int64_t m_stallStartMs = 0;
  int64_t m_stallPeakUnacked = 0;
  int64_t m_stallPeakRtt = 0;
  int m_lowSamples = 0;
  int64_t m_firstLowMs = 0;

  int64_t m_lastStallAtSec = 0;
  int64_t m_lastStallMs = 0;
};

//! One second of the chart: the worst delay seen in that second, or -1 when there is no data.
struct LinkLatencyBin
{
  int64_t delayMs = -1; //!< -1: nothing to draw this second (no data, or disconnected)
  LinkLatencyLevel level = LinkLatencyLevel::Ok;
  bool disconnected = false; //!< fork: the link was down during this second (no client / not connected)
};

//! The last kSeconds seconds of delay, for the tray chart. Pure, no clock of its own.
//! One sample is kept per second (the worst). While the link is up, a second without a
//! sample repeats the one before it: the core reports only changes (and an unchanged value
//! every 2 s), and on an idle link its reports can be further apart, so a missing sample
//! means "unchanged", never "gone". Only a disconnect() breaks the line: the seconds from
//! it to the next add() come out as disconnected bins.
class LinkLatencyHistory
{
public:
  static constexpr int kSeconds = 120;

  struct Disconnection
  {
    int64_t startMs = 0;
    int64_t endMs = -1; //!< -1 while still disconnected
  };

  void add(int64_t nowMs, int64_t delayMs, LinkLatencyLevel level)
  {
    // A clock jump or an out-of-order sample invalidates the timeline.
    if (m_hasLast && nowMs < m_lastMs) {
      clear();
    }
    m_lastMs = nowMs;
    m_hasLast = true;
    if (isDisconnected()) {
      m_gaps.back().endMs = nowMs; // a sample means the link is back
    }

    const int64_t second = nowMs / 1000;
    if (!m_entries.empty() && m_entries.back().second == second) {
      // Same second: keep the worst delay, and the level that came with it.
      if (delayMs > m_entries.back().delayMs) {
        m_entries.back().delayMs = delayMs;
        m_entries.back().level = level;
      }
    } else {
      m_entries.push_back(Entry{second, delayMs, level});
    }
    prune(second);
  }

  //! fork: the link went down at \p nowMs. Seconds from here to the next add() are disconnected.
  void disconnect(int64_t nowMs)
  {
    if (m_hasLast && nowMs < m_lastMs) {
      clear();
    }
    if (isDisconnected()) {
      return;
    }
    m_lastMs = nowMs;
    m_hasLast = true;
    m_gaps.push_back(Disconnection{nowMs, -1});
    prune(nowMs / 1000);
  }

  bool isDisconnected() const
  {
    return !m_gaps.empty() && m_gaps.back().endMs < 0;
  }

  //! The latest disconnection that still overlaps the window ending at \p nowMs, if any.
  std::optional<Disconnection> lastDisconnection(int64_t nowMs) const
  {
    if (m_gaps.empty()) {
      return std::nullopt;
    }
    const Disconnection &gap = m_gaps.back();
    const int64_t windowStartMs = (nowMs / 1000 - kSeconds + 1) * 1000;
    if (gap.endMs >= 0 && gap.endMs <= windowStartMs) {
      return std::nullopt;
    }
    return gap;
  }

  void clear()
  {
    m_entries.clear();
    m_gaps.clear();
    m_hasLast = false;
    m_lastMs = 0;
  }

  //! kSeconds bins, oldest first; the last one is the second that contains nowMs.
  std::vector<LinkLatencyBin> bins(int64_t nowMs) const
  {
    std::vector<LinkLatencyBin> out(kSeconds);
    const int64_t nowSecond = nowMs / 1000;
    const int64_t firstSecond = nowSecond - kSeconds + 1;

    size_t next = 0;
    for (int i = 0; i < kSeconds; ++i) {
      const int64_t second = firstSecond + i;
      while (next < m_entries.size() && m_entries[next].second < second) {
        ++next;
      }
      if (next < m_entries.size() && m_entries[next].second == second) {
        out[i].delayMs = m_entries[next].delayMs; // a sample wins, even in a second the link also dropped
        out[i].level = m_entries[next].level;
        continue;
      }
      if (downDuring(second, nowMs)) {
        out[i].disconnected = true;
        continue;
      }
      if (next == 0) {
        continue; // before the first sample
      }
      // Up and no sample: the last report still holds (see the class comment).
      out[i].delayMs = m_entries[next - 1].delayMs;
      out[i].level = m_entries[next - 1].level;
    }
    return out;
  }

private:
  struct Entry
  {
    int64_t second;
    int64_t delayMs;
    LinkLatencyLevel level;
  };

  bool downDuring(int64_t second, int64_t nowMs) const
  {
    const int64_t from = second * 1000;
    const int64_t to = from + 1000;
    for (const auto &gap : m_gaps) {
      const int64_t end = gap.endMs < 0 ? nowMs + 1 : gap.endMs;
      if (gap.startMs < to && end > from) {
        return true;
      }
    }
    return false;
  }

  void prune(int64_t second)
  {
    // Bounded memory: only what the window can reach.
    const int64_t oldest = second - kSeconds;
    while (!m_entries.empty() && m_entries.front().second < oldest) {
      m_entries.pop_front();
    }
    while (!m_gaps.empty() && m_gaps.front().endMs >= 0 && m_gaps.front().endMs / 1000 < oldest) {
      m_gaps.pop_front();
    }
  }

  std::deque<Entry> m_entries;
  std::deque<Disconnection> m_gaps;
  bool m_hasLast = false;
  int64_t m_lastMs = 0;
};

//! Statistics over the 2-minute window; empty and disconnected seconds are skipped.
struct LinkLatencySummary
{
  int seconds = 0;          //!< seconds with data
  int64_t typicalMs = 0;    //!< median
  int64_t p95Ms = 0;
  int64_t worstMs = 0;
  int stalls = 0;           //!< runs of Stall-level seconds
  int disconnections = 0;   //!< runs of disconnected seconds
  int disconnectedSeconds = 0;
};

//! Pure summary of one second-per-bin window (nearest-rank percentiles).
inline LinkLatencySummary summarizeLinkLatency(const std::vector<LinkLatencyBin> &bins)
{
  LinkLatencySummary summary;
  std::vector<int64_t> delays;
  delays.reserve(bins.size());
  bool inStall = false;
  bool inDisconnection = false;
  for (const auto &bin : bins) {
    if (bin.disconnected) {
      if (!inDisconnection) {
        ++summary.disconnections;
        inDisconnection = true;
      }
      ++summary.disconnectedSeconds;
      inStall = false;
      continue;
    }
    inDisconnection = false;
    if (bin.delayMs < 0) {
      inStall = false;
      continue;
    }
    delays.push_back(bin.delayMs);
    const bool stalled = bin.level == LinkLatencyLevel::Stall;
    if (stalled && !inStall) {
      ++summary.stalls;
    }
    inStall = stalled;
  }

  summary.seconds = static_cast<int>(delays.size());
  if (summary.seconds == 0) {
    return summary;
  }
  std::sort(delays.begin(), delays.end());
  // Nearest rank: ceil(p * n) with p = numerator / denominator, 1-based.
  const auto rank = [&](int numerator, int denominator) {
    const auto index =
        static_cast<size_t>((static_cast<int64_t>(numerator) * summary.seconds + denominator - 1) / denominator) - 1;
    return delays[index];
  };
  summary.typicalMs = rank(1, 2);
  summary.p95Ms = rank(95, 100);
  summary.worstMs = delays.back();
  return summary;
}

//! Packets resent within the last kSeconds, from a cumulative counter that restarts on reconnect.
class LinkCounterWindow
{
public:
  void add(int64_t nowMs, uint64_t total)
  {
    if (!m_hasLast) {
      m_hasLast = true;
      m_lastTotal = total;
      return;
    }
    const uint64_t increment = total >= m_lastTotal ? total - m_lastTotal : 0;
    m_lastTotal = total;
    if (increment > 0) {
      m_increments.push_back(Entry{nowMs, increment});
    }
    prune(nowMs);
  }

  uint64_t inWindow(int64_t nowMs) const
  {
    const int64_t cutoff = nowMs - static_cast<int64_t>(LinkLatencyHistory::kSeconds) * 1000;
    uint64_t sum = 0;
    for (const auto &entry : m_increments) {
      if (entry.timeMs >= cutoff) {
        sum += entry.value;
      }
    }
    return sum;
  }

  void clear()
  {
    m_increments.clear();
    m_hasLast = false;
    m_lastTotal = 0;
  }

private:
  struct Entry
  {
    int64_t timeMs;
    uint64_t value;
  };

  void prune(int64_t nowMs)
  {
    const int64_t cutoff = nowMs - static_cast<int64_t>(LinkLatencyHistory::kSeconds) * 1000;
    while (!m_increments.empty() && m_increments.front().timeMs < cutoff) {
      m_increments.pop_front();
    }
  }

  std::deque<Entry> m_increments;
  bool m_hasLast = false;
  uint64_t m_lastTotal = 0;
};

//! Parsed form of the DESKFLOW_LINK state line.
struct LinkStatusLine
{
  std::string clientName;
  int64_t delayMs = 0;
  LinkLatencyLevel level = LinkLatencyLevel::Ok;
  int64_t rttcur = 0;
  int64_t srtt = 0;
  int64_t unacked = 0;
  int64_t backlogMs = 0;
  int64_t retransDelta = 0;
  uint64_t retransTotal = 0;
  int64_t lastStallAtSec = 0;
  int64_t lastStallMs = 0;
};

inline const char *linkLatencyLevelName(LinkLatencyLevel level)
{
  switch (level) {
  case LinkLatencyLevel::Ok:
    return "ok";
  case LinkLatencyLevel::Slow:
    return "slow";
  case LinkLatencyLevel::Stall:
    return "stall";
  }
  return "ok";
}

inline std::optional<LinkLatencyLevel> parseLinkLatencyLevel(const std::string &text)
{
  if (text == "ok") {
    return LinkLatencyLevel::Ok;
  }
  if (text == "slow") {
    return LinkLatencyLevel::Slow;
  }
  if (text == "stall") {
    return LinkLatencyLevel::Stall;
  }
  return std::nullopt;
}

//! Percent-encode the client name so that names with spaces stay one token.
inline std::string escapeLinkName(const std::string &name)
{
  static constexpr char hex[] = "0123456789ABCDEF";
  std::string out;
  out.reserve(name.size());
  for (const unsigned char c : name) {
    if (c == '%' || c == ' ' || c <= 0x20 || c >= 0x7f) {
      out += '%';
      out += hex[c >> 4];
      out += hex[c & 0xf];
    } else {
      out += static_cast<char>(c);
    }
  }
  return out;
}

inline std::string unescapeLinkName(const std::string &name)
{
  const auto nibble = [](char c) -> int {
    if (c >= '0' && c <= '9') {
      return c - '0';
    }
    if (c >= 'A' && c <= 'F') {
      return c - 'A' + 10;
    }
    if (c >= 'a' && c <= 'f') {
      return c - 'a' + 10;
    }
    return -1;
  };

  std::string out;
  out.reserve(name.size());
  for (size_t i = 0; i < name.size(); ++i) {
    if (name[i] == '%' && i + 2 < name.size()) {
      const int hi = nibble(name[i + 1]);
      const int lo = nibble(name[i + 2]);
      if (hi >= 0 && lo >= 0) {
        out += static_cast<char>((hi << 4) | lo);
        i += 2;
        continue;
      }
    }
    out += name[i];
  }
  return out;
}

template <typename T> inline bool parseLinkInt(const std::string &text, T &out)
{
  if (text.empty()) {
    return false;
  }
  T value = 0;
  const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (error != std::errc() || end != text.data() + text.size()) {
    return false;
  }
  out = value;
  return true;
}

//! The one format used by the core writer and the GUI reader.
inline std::string formatLinkStatusLine(const LinkStatusLine &line)
{
  return "DESKFLOW_LINK name=" + escapeLinkName(line.clientName) + " delay=" + std::to_string(line.delayMs) +
         " level=" + linkLatencyLevelName(line.level) + " rtt=" + std::to_string(line.rttcur) +
         " srtt=" + std::to_string(line.srtt) + " unacked=" + std::to_string(line.unacked) +
         " backlog=" + std::to_string(line.backlogMs) + " retrans=" + std::to_string(line.retransDelta) +
         " last_stall_at=" + std::to_string(line.lastStallAtSec) +
         " last_stall_ms=" + std::to_string(line.lastStallMs) +
         " retrans_total=" + std::to_string(line.retransTotal);
}

//! fork: the server sends each client its own status over the options channel (kOptionLink*).
inline OptionsList linkStatusOptions(const LinkStatusLine &line)
{
  const auto u32 = [](int64_t value) {
    return static_cast<uint32_t>(std::clamp<int64_t>(value, 0, static_cast<int64_t>(UINT32_MAX)));
  };
  return {kOptionLinkDelay,   u32(line.delayMs),        kOptionLinkLevel,   static_cast<uint32_t>(line.level),
          kOptionLinkStallAt, u32(line.lastStallAtSec), kOptionLinkStallMs, u32(line.lastStallMs)};
}

//! The client side of linkStatusOptions(): nullopt when \p options carry no delay.
inline std::optional<LinkStatusLine> linkStatusFromOptions(const OptionsList &options, const std::string &name)
{
  if (options.size() % 2 != 0) {
    return std::nullopt;
  }
  LinkStatusLine line;
  line.clientName = name;
  bool hasDelay = false;
  for (size_t i = 0; i + 1 < options.size(); i += 2) {
    const uint32_t value = options[i + 1];
    if (options[i] == kOptionLinkDelay) {
      line.delayMs = value;
      hasDelay = true;
    } else if (options[i] == kOptionLinkLevel) {
      line.level = value <= static_cast<uint32_t>(LinkLatencyLevel::Stall) ? static_cast<LinkLatencyLevel>(value)
                                                                           : LinkLatencyLevel::Ok;
    } else if (options[i] == kOptionLinkStallAt) {
      line.lastStallAtSec = value;
    } else if (options[i] == kOptionLinkStallMs) {
      line.lastStallMs = value;
    }
  }
  if (!hasDelay) {
    return std::nullopt;
  }
  return line;
}

//! fork: DESKFLOW_LINK lines go to stdout only for the GUI that started the core (it sets this).
inline bool linkStatusLinesWanted()
{
  static const bool wanted = std::getenv("DESKFLOW_GUI_LINK") != nullptr;
  return wanted;
}

inline std::optional<LinkStatusLine> parseLinkStatusLine(const std::string &line)
{
  static const std::string prefix = "DESKFLOW_LINK ";
  if (!line.starts_with(prefix)) {
    return std::nullopt;
  }

  LinkStatusLine out;
  bool gotName = false;
  size_t pos = prefix.size();
  while (pos < line.size()) {
    const auto space = line.find(' ', pos);
    const auto token = line.substr(pos, space == std::string::npos ? std::string::npos : space - pos);
    if (!token.empty()) {
      const auto equals = token.find('=');
      if (equals == std::string::npos) {
        return std::nullopt;
      }
      const auto key = token.substr(0, equals);
      const auto value = token.substr(equals + 1);

      if (key == "name") {
        out.clientName = unescapeLinkName(value);
        gotName = true;
      } else if (key == "level") {
        const auto level = parseLinkLatencyLevel(value);
        if (!level.has_value()) {
          return std::nullopt;
        }
        out.level = *level;
      } else if (key == "delay") {
        if (!parseLinkInt(value, out.delayMs)) {
          return std::nullopt;
        }
      } else if (key == "rtt") {
        if (!parseLinkInt(value, out.rttcur)) {
          return std::nullopt;
        }
      } else if (key == "srtt") {
        if (!parseLinkInt(value, out.srtt)) {
          return std::nullopt;
        }
      } else if (key == "unacked") {
        if (!parseLinkInt(value, out.unacked)) {
          return std::nullopt;
        }
      } else if (key == "backlog") {
        if (!parseLinkInt(value, out.backlogMs)) {
          return std::nullopt;
        }
      } else if (key == "retrans") {
        if (!parseLinkInt(value, out.retransDelta)) {
          return std::nullopt;
        }
      } else if (key == "retrans_total") {
        int64_t parsed = 0;
        if (!parseLinkInt(value, parsed)) {
          return std::nullopt;
        }
        out.retransTotal = static_cast<uint64_t>(parsed);
      } else if (key == "last_stall_at") {
        if (!parseLinkInt(value, out.lastStallAtSec)) {
          return std::nullopt;
        }
      } else if (key == "last_stall_ms") {
        if (!parseLinkInt(value, out.lastStallMs)) {
          return std::nullopt;
        }
      }
      // Unknown keys are ignored so that a later format can add fields.
    }
    if (space == std::string::npos) {
      break;
    }
    pos = space + 1;
  }

  if (!gotName) {
    return std::nullopt;
  }
  return out;
}

} // namespace deskflow
