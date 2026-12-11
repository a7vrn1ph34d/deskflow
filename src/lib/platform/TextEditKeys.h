/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "deskflow/KeyTypes.h"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace deskflow {

/**
 * fork: macOS text editing keys on a Linux client.
 *
 * On macOS, Control+A/E/B/F/P/N/D/H/K... edit text in every text field (Cocoa text system, Emacs
 * style). Linux has no shared text system, so the client translates the chord into the keys every
 * toolkit understands (Home, End, arrows, Delete...). The table is a small text file:
 *
 *     # Mac Control + letter = keys sent (xkb keysym names, "S-" adds Shift)
 *     a = Home
 *     k = S-End Delete
 *
 * This class only parses and looks up; EiKeyState does the sending, because only the device that
 * holds the modifier can release it (the compositor counts presses per key across devices).
 */
class TextEditKeys
{
public:
  struct Step
  {
    std::uint32_t keysym = 0;
    bool shift = false;
  };
  using Sequence = std::vector<Step>;

  /// Parses table text. Bad lines are skipped and described in \p errors. Returns false if any.
  bool parse(const std::string &text, std::vector<std::string> *errors = nullptr);

  /// The sequence for a letter key (either case), or nullptr. With Shift held only single-key entries
  /// apply (Shift+Control+A = Shift+Home extends the selection); a sequence like "S-End Delete" with
  /// Shift would become Shift+Delete, which is Cut.
  const Sequence *lookup(KeyID id, bool shiftHeld = false) const;

  bool empty() const
  {
    return m_table.empty();
  }

  std::size_t size() const
  {
    return m_table.size();
  }

  /// True when the modifiers are exactly "Mac Control" (sent as Super by the server's
  /// modifierCtrl=super option), optionally with Shift: no Command (Control), Option (Alt), etc.
  static bool isMacControlChord(KeyModifierMask mask);

private:
  std::map<char, Sequence> m_table;
};

} // namespace deskflow
