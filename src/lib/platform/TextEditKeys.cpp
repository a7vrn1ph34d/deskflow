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
    const auto source = trim(line.substr(0, eq));
    const auto plus = source.find('+');
    const auto modName = plus == std::string::npos ? std::string() : source.substr(0, plus);
    Chord chord = Chord::None;
    if (modName == "Control")
      chord = Chord::Control;
    else if (modName == "Command")
      chord = Chord::Command;
    else if (modName == "Option")
      chord = Chord::Option;
    if (chord == Chord::None) {
      fail(lineNo, "source must start with Control+, Command+ or Option+: '" + source + "'");
      continue;
    }
    const auto keyName = source.substr(plus + 1);
    const auto keyId = keyName.size() == 1 && std::isalpha(static_cast<unsigned char>(keyName[0]))
                           ? static_cast<KeyID>(std::tolower(static_cast<unsigned char>(keyName[0])))
                           : keyIdFor(xkb_keysym_from_name(keyName.c_str(), XKB_KEYSYM_NO_FLAGS));
    if (keyId == 0) {
      fail(lineNo, "unknown source key '" + keyName + "'");
      continue;
    }

    Sequence seq;
    std::istringstream words(line.substr(eq + 1));
    std::string word;
    bool bad = false;
    while (words >> word) {
      Step step;
      for (;;) {
        if (word.rfind("S-", 0) == 0)
          step.shift = true;
        else if (word.rfind("C-", 0) == 0)
          step.control = true;
        else
          break;
        word.erase(0, 2);
      }
      if (!seq.empty() && (step.shift || step.control)) {
        fail(lineNo, "only the first key may have S- or C-");
        bad = true;
        break;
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
    if (seq.empty() || seq.size() > 2) {
      fail(lineNo, "need one or two keys after '='");
      continue;
    }
    m_table[{chord, keyId}] = seq;
  }
  return ok;
}

const TextEditKeys::Sequence *TextEditKeys::lookup(Chord chord, KeyID id, bool shiftHeld) const
{
  if (chord == Chord::None)
    return nullptr;
  if (id <= 0x7f && std::isalpha(static_cast<int>(id)))
    id = static_cast<KeyID>(std::tolower(static_cast<int>(id)));
  const auto it = m_table.find({chord, id});
  if (it == m_table.end())
    return nullptr;
  if (shiftHeld && it->second.size() != 1)
    return nullptr;
  return &it->second;
}

TextEditKeys::Chord TextEditKeys::chordFor(KeyModifierMask mask)
{
  const auto mods = mask & (KeyModifierSuper | KeyModifierControl | KeyModifierAlt | KeyModifierMeta | KeyModifierAltGr);
  if (mods == KeyModifierSuper)
    return Chord::Control;
  if (mods == KeyModifierControl)
    return Chord::Command;
  if (mods == KeyModifierAlt)
    return Chord::Option;
  return Chord::None;
}

KeyID TextEditKeys::keyIdFor(std::uint32_t keysym)
{
  if (keysym >= 'a' && keysym <= 'z')
    return keysym;
  if (keysym >= 'A' && keysym <= 'Z')
    return keysym - 'A' + 'a';
  if (keysym >= 0xff00 && keysym <= 0xffff)
    return keysym - 0x1000;
  return 0;
}

} // namespace deskflow
