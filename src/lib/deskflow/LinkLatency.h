/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <algorithm>
#include <charconv>
#include <cstdint>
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
  int64_t delayMs = -1;
  LinkLatencyLevel level = LinkLatencyLevel::Ok;
};

//! The last kSeconds seconds of delay, for the tray chart. Pure, no clock of its own.
//! One sample is kept per second; gaps shorter than kHoldMs are bridged so the core's
//! "unchanged value every 2 s" reports still draw as a continuous bar.
class LinkLatencyHistory
{
public:
  static constexpr int kSeconds = 120;
  static constexpr int64_t kHoldMs = 2500; // the core repeats an unchanged value every 2 s

  void add(int64_t nowMs, int64_t delayMs, LinkLatencyLevel level)
  {
    // A clock jump or an out-of-order sample invalidates the timeline.
    if (m_hasLast && nowMs < m_lastMs) {
      clear();
    }
    m_lastMs = nowMs;
    m_hasLast = true;

    const int64_t second = nowMs / 1000;
    if (!m_entries.empty() && m_entries.back().second == second) {
      // Same second: keep the worst delay, and the level that came with it; the time is the
      // newest sample's, so the gap to the next second is measured from the latest report.
      m_entries.back().timeMs = nowMs;
      if (delayMs > m_entries.back().delayMs) {
        m_entries.back().delayMs = delayMs;
        m_entries.back().level = level;
      }
    } else {
      m_entries.push_back(Entry{second, nowMs, delayMs, level});
    }

    // Bounded memory: one entry per second, and only what the window can reach.
    // One extra second before the window is needed to fill its first bin.
    const int64_t oldest = second - kSeconds;
    while (!m_entries.empty() && m_entries.front().second < oldest) {
      m_entries.pop_front();
    }
  }

  void clear()
  {
    m_entries.clear();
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
        out[i].delayMs = m_entries[next].delayMs;
        out[i].level = m_entries[next].level;
        continue;
      }

      // No sample in this second: bridge it only when the surrounding samples
      // are close enough (or, for the tail, when nowMs is close to the last one).
      if (next == 0) {
        continue; // before the first sample
      }
      const Entry &prev = m_entries[next - 1];
      const bool hasNext = next < m_entries.size();
      const int64_t gap = hasNext ? m_entries[next].timeMs - prev.timeMs : second * 1000 - prev.timeMs;
      if (gap <= kHoldMs) {
        out[i].delayMs = prev.delayMs;
        out[i].level = prev.level;
      }
    }
    return out;
  }

private:
  struct Entry
  {
    int64_t second;
    int64_t timeMs;
    int64_t delayMs;
    LinkLatencyLevel level;
  };

  std::deque<Entry> m_entries;
  bool m_hasLast = false;
  int64_t m_lastMs = 0;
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
         " last_stall_ms=" + std::to_string(line.lastStallMs);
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
