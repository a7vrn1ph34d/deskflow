/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "TextEditKeysTests.h"

#include "platform/TextEditKeys.h"

#include <xkbcommon/xkbcommon-keysyms.h>

using deskflow::TextEditKeys;

using Chord = TextEditKeys::Chord;

void TextEditKeysTests::parse_cocoaTable_allEntries()
{
  TextEditKeys keys;
  std::vector<std::string> errors;
  QVERIFY(keys.parse(
      "# comment\n"
      "Control+a = Home\n"
      "Control+e = End   # trailing comment\n"
      "Control+k = S-End Delete\n"
      "\n"
      "Command+Left = Home\n"
      "Command+Up = C-Home\n"
      "Command+BackSpace = S-Home BackSpace\n"
      "Option+Left = C-Left\n"
      "Option+Right = C-S-Right\n",
      &errors
  ));
  QVERIFY(errors.empty());
  QCOMPARE(keys.size(), std::size_t(8));

  const auto *k = keys.lookup(Chord::Control, 'k');
  QVERIFY(k != nullptr);
  QCOMPARE(k->size(), std::size_t(2));
  QCOMPARE((*k)[0].keysym, std::uint32_t(XKB_KEY_End));
  QVERIFY((*k)[0].shift);
  QVERIFY(!(*k)[0].control);
  QCOMPARE((*k)[1].keysym, std::uint32_t(XKB_KEY_Delete));
  QVERIFY(!(*k)[1].shift);

  const auto *left = keys.lookup(Chord::Command, kKeyLeft);
  QVERIFY(left != nullptr);
  QCOMPARE((*left)[0].keysym, std::uint32_t(XKB_KEY_Home));
  QVERIFY(!(*left)[0].control);

  const auto *up = keys.lookup(Chord::Command, kKeyUp);
  QVERIFY(up != nullptr);
  QVERIFY((*up)[0].control);

  const auto *word = keys.lookup(Chord::Option, kKeyLeft);
  QVERIFY(word != nullptr);
  QCOMPARE((*word)[0].keysym, std::uint32_t(XKB_KEY_Left));
  QVERIFY((*word)[0].control);
  QVERIFY(!(*word)[0].shift);

  const auto *both = keys.lookup(Chord::Option, kKeyRight);
  QVERIFY(both != nullptr && (*both)[0].control && (*both)[0].shift);

  QVERIFY(keys.lookup(Chord::Command, kKeyBackSpace) != nullptr);
  // same key, other chord: not in the table
  QVERIFY(keys.lookup(Chord::Option, kKeyUp) == nullptr);
  QVERIFY(keys.lookup(Chord::Control, kKeyLeft) == nullptr);
  QVERIFY(keys.lookup(Chord::None, 'a') == nullptr);
}

void TextEditKeysTests::parse_badLines_skippedAndReported()
{
  TextEditKeys keys;
  std::vector<std::string> errors;
  QVERIFY(!keys.parse(
      "Control+a = Home\n"
      "a = End\n"                       // no chord
      "Hyper+b = Left\n"                // unknown chord
      "Control+NoSuchKey = Left\n"      // unknown source key
      "Control+b = NoSuchKey\n"         // unknown output key
      "Control+c\n"                     // no '='
      "Control+d =\n"                   // nothing after '='
      "Control+g = Home End Left\n"     // three keys
      "Control+h = Home S-End\n"        // modifier on the second key
      "Option+Right = C-Right\n",
      &errors
  ));
  QCOMPARE(errors.size(), std::size_t(8));
  QCOMPARE(keys.size(), std::size_t(2));
  QVERIFY(keys.lookup(Chord::Control, 'a') != nullptr);
  QVERIFY(keys.lookup(Chord::Option, kKeyRight) != nullptr);
  QVERIFY(keys.lookup(Chord::Control, 'b') == nullptr);
}

void TextEditKeysTests::lookup_eitherCase_shiftOnlySingleKey()
{
  TextEditKeys keys;
  QVERIFY(keys.parse("Control+a = Home\nControl+k = S-End Delete\nCommand+BackSpace = S-Home BackSpace\n"));
  QVERIFY(keys.lookup(Chord::Control, 'a') != nullptr);
  QVERIFY(keys.lookup(Chord::Control, 'A') != nullptr);
  QVERIFY(keys.lookup(Chord::Control, '1') == nullptr);
  QVERIFY(keys.lookup(Chord::Control, 0xEF50) == nullptr);
  QVERIFY(TextEditKeys().empty());

  // with Shift only single-key entries apply (Shift+Delete would cut)
  QVERIFY(keys.lookup(Chord::Control, 'a', true) != nullptr);
  QVERIFY(keys.lookup(Chord::Control, 'k', false) != nullptr);
  QVERIFY(keys.lookup(Chord::Control, 'k', true) == nullptr);
  QVERIFY(keys.lookup(Chord::Command, kKeyBackSpace, true) == nullptr);
}

void TextEditKeysTests::chordFor_singleMacModifier()
{
  QVERIFY(TextEditKeys::chordFor(KeyModifierSuper) == Chord::Control);
  QVERIFY(TextEditKeys::chordFor(KeyModifierSuper | KeyModifierShift) == Chord::Control);
  QVERIFY(TextEditKeys::chordFor(KeyModifierSuper | KeyModifierNumLock) == Chord::Control);
  QVERIFY(TextEditKeys::chordFor(KeyModifierControl) == Chord::Command);
  QVERIFY(TextEditKeys::chordFor(KeyModifierControl | KeyModifierShift) == Chord::Command);
  QVERIFY(TextEditKeys::chordFor(KeyModifierAlt) == Chord::Option);
  QVERIFY(TextEditKeys::chordFor(KeyModifierAlt | KeyModifierShift | KeyModifierCapsLock) == Chord::Option);
  QVERIFY(TextEditKeys::chordFor(0) == Chord::None);
  QVERIFY(TextEditKeys::chordFor(KeyModifierShift) == Chord::None);
  QVERIFY(TextEditKeys::chordFor(KeyModifierSuper | KeyModifierControl) == Chord::None); // Control+Command
  QVERIFY(TextEditKeys::chordFor(KeyModifierControl | KeyModifierAlt) == Chord::None);   // Command+Option
  QVERIFY(TextEditKeys::chordFor(KeyModifierAltGr) == Chord::None);
}

void TextEditKeysTests::keyIdFor_lettersAndFunctionKeys()
{
  QCOMPARE(TextEditKeys::keyIdFor('a'), KeyID('a'));
  QCOMPARE(TextEditKeys::keyIdFor('Q'), KeyID('q'));
  QCOMPARE(TextEditKeys::keyIdFor(XKB_KEY_Left), kKeyLeft);
  QCOMPARE(TextEditKeys::keyIdFor(XKB_KEY_BackSpace), kKeyBackSpace);
  QCOMPARE(TextEditKeys::keyIdFor(XKB_KEY_Delete), kKeyDelete);
  QCOMPARE(TextEditKeys::keyIdFor(XKB_KEY_NoSymbol), KeyID(0));
  QCOMPARE(TextEditKeys::keyIdFor('1'), KeyID(0));
}

QTEST_MAIN(TextEditKeysTests)
