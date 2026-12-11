/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "platform/TextEditKeys.h"

#include <xkbcommon/xkbcommon.h>

#include <cctype>
#include <sstream>

namespace deskflow {

namespace {
std::string trim(const std::string &s)
{
  const auto b = s.find_first_not_of(" \t\r");
  if (b == std::string::npos)
    return {};
  const auto e = s.find_last_not_of(" \t\r");
  return s.substr(b, e - b + 1);
}
} // namespace

bool TextEditKeys::parse(const std::string &text, std::vector<std::string> *errors)
{
  m_table.clear();
  bool ok = true;
  auto fail = [&](int lineNo, const std::string &why) {
    ok = false;
    if (errors)
      errors->push_back("line " + std::to_string(lineNo) + ": " + why);
  };

  std::istringstream in(text);
  std::string line;
  int lineNo = 0;
  while (std::getline(in, line)) {
    lineNo++;
    if (const auto hash = line.find('#'); hash != std::string::npos)
      line.erase(hash);
    line = trim(line);
    if (line.empty())
      continue;

    const auto eq = line.find('=');
    if (eq == std::string::npos) {
      fail(lineNo, "missing '='");
      continue;
    }
    const auto key = trim(line.substr(0, eq));
    if (key.size() != 1 || !std::isalpha(static_cast<unsigned char>(key[0]))) {
      fail(lineNo, "key must be one letter: '" + key + "'");
      continue;
    }

    Sequence seq;
    std::istringstream words(line.substr(eq + 1));
    std::string word;
    bool bad = false;
    while (words >> word) {
      Step step;
      if (word.rfind("S-", 0) == 0) {
        step.shift = true;
        word.erase(0, 2);
      }
      step.keysym = xkb_keysym_from_name(word.c_str(), XKB_KEYSYM_NO_FLAGS);
      if (step.keysym == XKB_KEY_NoSymbol) {
        fail(lineNo, "unknown key name '" + word + "'");
        bad = true;
        break;
      }
      seq.push_back(step);
    }
    if (bad)
      continue;
    if (seq.empty()) {
      fail(lineNo, "no keys after '='");
      continue;
    }
    m_table[static_cast<char>(std::tolower(static_cast<unsigned char>(key[0])))] = seq;
  }
  return ok;
}

const TextEditKeys::Sequence *TextEditKeys::lookup(KeyID id, bool shiftHeld) const
{
  if (id > 0x7f || !std::isalpha(static_cast<int>(id)))
    return nullptr;
  const auto it = m_table.find(static_cast<char>(std::tolower(static_cast<int>(id))));
  if (it == m_table.end())
    return nullptr;
  if (shiftHeld && it->second.size() != 1)
    return nullptr;
  return &it->second;
}

bool TextEditKeys::isMacControlChord(KeyModifierMask mask)
{
  constexpr KeyModifierMask others = KeyModifierControl | KeyModifierAlt | KeyModifierMeta | KeyModifierAltGr;
  return (mask & KeyModifierSuper) != 0 && (mask & others) == 0;
}

} // namespace deskflow
