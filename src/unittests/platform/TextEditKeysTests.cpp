/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "TextEditKeysTests.h"

#include "platform/TextEditKeys.h"

#include <xkbcommon/xkbcommon-keysyms.h>

using deskflow::TextEditKeys;

void TextEditKeysTests::parse_cocoaTable_allEntries()
{
  TextEditKeys keys;
  std::vector<std::string> errors;
  QVERIFY(keys.parse(
      "# comment\n"
      "a = Home\n"
      "e = End   # trailing comment\n"
      "k = S-End Delete\n"
      "\n"
      "o = Return Left\n",
      &errors
  ));
  QVERIFY(errors.empty());
  QCOMPARE(keys.size(), std::size_t(4));

  const auto *k = keys.lookup('k');
  QVERIFY(k != nullptr);
  QCOMPARE(k->size(), std::size_t(2));
  QCOMPARE((*k)[0].keysym, std::uint32_t(XKB_KEY_End));
  QVERIFY((*k)[0].shift);
  QCOMPARE((*k)[1].keysym, std::uint32_t(XKB_KEY_Delete));
  QVERIFY(!(*k)[1].shift);
}

void TextEditKeysTests::parse_badLines_skippedAndReported()
{
  TextEditKeys keys;
  std::vector<std::string> errors;
  QVERIFY(!keys.parse("a = Home\nab = End\nb = NoSuchKey\nc\nd =\nf = Right\n", &errors));
  QCOMPARE(errors.size(), std::size_t(4));
  QCOMPARE(keys.size(), std::size_t(2));
  QVERIFY(keys.lookup('a') != nullptr);
  QVERIFY(keys.lookup('f') != nullptr);
  QVERIFY(keys.lookup('b') == nullptr);
}

void TextEditKeysTests::lookup_eitherCase_nonLetterNull()
{
  TextEditKeys keys;
  QVERIFY(keys.parse("a = Home\n"));
  QVERIFY(keys.lookup('a') != nullptr);
  QVERIFY(keys.lookup('A') != nullptr);
  QVERIFY(keys.lookup('1') == nullptr);
  QVERIFY(keys.lookup(0xEF50) == nullptr); // a non-ASCII KeyID
  QVERIFY(TextEditKeys().empty());

  // with Shift only single-key entries apply (Shift+Delete would cut)
  QVERIFY(keys.parse("a = Home\nk = S-End Delete\n"));
  QVERIFY(keys.lookup('a', true) != nullptr);
  QVERIFY(keys.lookup('k', false) != nullptr);
  QVERIFY(keys.lookup('k', true) == nullptr);
}

void TextEditKeysTests::isMacControlChord_onlySuperWithOptionalShift()
{
  QVERIFY(TextEditKeys::isMacControlChord(KeyModifierSuper));
  QVERIFY(TextEditKeys::isMacControlChord(KeyModifierSuper | KeyModifierShift));
  QVERIFY(TextEditKeys::isMacControlChord(KeyModifierSuper | KeyModifierNumLock));
  QVERIFY(!TextEditKeys::isMacControlChord(0));
  QVERIFY(!TextEditKeys::isMacControlChord(KeyModifierControl));                    // Command
  QVERIFY(!TextEditKeys::isMacControlChord(KeyModifierSuper | KeyModifierControl)); // Command+Control
  QVERIFY(!TextEditKeys::isMacControlChord(KeyModifierSuper | KeyModifierAlt));     // Option+Control
}

QTEST_MAIN(TextEditKeysTests)
