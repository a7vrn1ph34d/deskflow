/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "UhidKeyboardTests.h"

#include "platform/UhidKeyboard.h"

using deskflow::UhidKeyboard;

void UhidKeyboardTests::usageForMacKey_lettersModifiersArrows()
{
  // kVK_ANSI_A, kVK_ANSI_Z, kVK_ANSI_1, kVK_Return, kVK_Delete (backspace), kVK_ForwardDelete
  QCOMPARE(UhidKeyboard::usageForMacKey(0x00), 0x04);
  QCOMPARE(UhidKeyboard::usageForMacKey(0x06), 0x1d);
  QCOMPARE(UhidKeyboard::usageForMacKey(0x12), 0x1e);
  QCOMPARE(UhidKeyboard::usageForMacKey(0x24), 0x28);
  QCOMPARE(UhidKeyboard::usageForMacKey(0x33), 0x2a);
  QCOMPARE(UhidKeyboard::usageForMacKey(0x75), 0x4c);
  // Control, Option, Command, Shift, right Command, Caps Lock, F18
  QCOMPARE(UhidKeyboard::usageForMacKey(0x3b), 0xe0);
  QCOMPARE(UhidKeyboard::usageForMacKey(0x3a), 0xe2);
  QCOMPARE(UhidKeyboard::usageForMacKey(0x37), 0xe3);
  QCOMPARE(UhidKeyboard::usageForMacKey(0x38), 0xe1);
  QCOMPARE(UhidKeyboard::usageForMacKey(0x36), 0xe7);
  QCOMPARE(UhidKeyboard::usageForMacKey(0x39), 0x39);
  QCOMPARE(UhidKeyboard::usageForMacKey(0x4f), 0x6d);
  // F1, F12, arrows left/right/down/up, Home, End
  QCOMPARE(UhidKeyboard::usageForMacKey(0x7a), 0x3a);
  QCOMPARE(UhidKeyboard::usageForMacKey(0x6f), 0x45);
  QCOMPARE(UhidKeyboard::usageForMacKey(0x7b), 0x50);
  QCOMPARE(UhidKeyboard::usageForMacKey(0x7c), 0x4f);
  QCOMPARE(UhidKeyboard::usageForMacKey(0x7d), 0x51);
  QCOMPARE(UhidKeyboard::usageForMacKey(0x7e), 0x52);
  QCOMPARE(UhidKeyboard::usageForMacKey(0x73), 0x4a);
  QCOMPARE(UhidKeyboard::usageForMacKey(0x77), 0x4d);
}

void UhidKeyboardTests::usageForMacKey_noUsage()
{
  QCOMPARE(UhidKeyboard::usageForMacKey(0x3f), 0); // fn: not a HID keyboard key
  QCOMPARE(UhidKeyboard::usageForMacKey(0x34), 0); // unassigned
  QCOMPARE(UhidKeyboard::usageForMacKey(0x80), 0);
  QCOMPARE(UhidKeyboard::usageForMacKey(0xffff), 0);
}

void UhidKeyboardTests::report_layout()
{
  const auto r = UhidKeyboard::report(0x09, {0x04, 0x4a, 0, 0, 0, 0});
  const std::array<std::uint8_t, 10> want{1, 0x09, 0, 0x04, 0x4a, 0, 0, 0, 0, 0};
  QCOMPARE(r, want);
}

QTEST_MAIN(UhidKeyboardTests)
