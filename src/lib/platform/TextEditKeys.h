/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "deskflow/KeyTypes.h"

#include <cstdint>
#include <map>
#include <utility>
#include <string>
#include <vector>

namespace deskflow {

/**
 * fork: macOS text editing keys on a Linux client.
 *
 * On macOS, Control+A/E/B/F..., Command+Left/Right/Up/Down/Delete and Option+Left/Right/Delete edit
 * text in every text field (Cocoa text system). Linux has no shared text system, so the client
 * translates the chord into the keys every toolkit understands (Home, End, Ctrl+Left...). The table
 * is a small text file:
 *
 *     # Mac chord = keys sent (xkb keysym names; "S-" adds Shift, "C-" adds Control)
 *     Control+a = Home
 *     Control+k = S-End Delete
 *     Option+Left = C-Left
 *
 * This class only parses and looks up; EiKeyState does the sending, because only the device that
 * holds the modifier can release it (the compositor counts presses per key across devices).
 */
class TextEditKeys
{
public:
  /// The Mac modifier the chord is made with.
  enum class Chord
  {
    None,
    Control, // Mac Control, sent as Super by the server (modifierCtrl=super)
    Command, // Mac Command, sent as Control (modifierSuper=ctrl)
    Option,  // Mac Option, sent as Alt
  };

  struct Step
  {
    std::uint32_t keysym = 0;
    bool shift = false;
    bool control = false;
  };
  using Sequence = std::vector<Step>;

  /// Parses table text. Bad lines are skipped and described in \p errors. Returns false if any.
  bool parse(const std::string &text, std::vector<std::string> *errors = nullptr);

  /// The sequence for a chord and key (letters in either case), or nullptr. With Shift held only
  /// single-key entries apply (Shift+Command+Left = Shift+Home extends the selection); a sequence
  /// like "S-End Delete" with Shift would become Shift+Delete, which is Cut.
  const Sequence *lookup(Chord chord, KeyID id, bool shiftHeld = false) const;

  bool empty() const
  {
    return m_table.empty();
  }

  std::size_t size() const
  {
    return m_table.size();
  }

  /// Which single Mac modifier is held (Shift and lock keys allowed alongside), or None when there
  /// is none or more than one: Super = Control, Control = Command, Alt = Option.
  static Chord chordFor(KeyModifierMask mask);

  /// Table key for a keysym: lower-case ASCII for letters, the KeyID (keysym - 0x1000) for the
  /// 0xffxx function keysyms, 0 if not usable.
  static KeyID keyIdFor(std::uint32_t keysym);

private:
  std::map<std::pair<Chord, KeyID>, Sequence> m_table;
};

} // namespace deskflow
