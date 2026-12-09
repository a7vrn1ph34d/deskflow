/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

// fork: trackpad touch frames sent from a macOS server to a Linux client
// (kMsgDTouchFrame). Each finger is one uint32: 3 bits slot, 14 bits x,
// 14 bits y; x and y are normalized trackpad positions, origin top-left.

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace deskflow::touch {

inline constexpr int kMaxFingers = 5;
inline constexpr uint32_t kPosMax = (1u << 14) - 1;

inline uint32_t pack(uint32_t slot, double x, double y)
{
  const auto q = [](double v) { return static_cast<uint32_t>(std::lround(std::clamp(v, 0.0, 1.0) * kPosMax)); };
  return ((slot & 0x7u) << 28) | (q(x) << 14) | q(y);
}

inline void unpack(uint32_t v, uint32_t &slot, double &x, double &y)
{
  slot = (v >> 28) & 0x7u;
  x = static_cast<double>((v >> 14) & kPosMax) / kPosMax;
  y = static_cast<double>(v & kPosMax) / kPosMax;
}

} // namespace deskflow::touch
