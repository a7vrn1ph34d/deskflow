/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "OSXSyntheticButtonTests.h"

#include "platform/OSXSyntheticButton.h"

using namespace deskflow::osx;

namespace {

const int64_t kLeft = kSyntheticLeftArrow;
const int64_t kRight = kSyntheticRightArrow;
const int64_t kUpArrow = 0x7E;
const int64_t kKeyA = 0x00;

// what OSXComputer::onSyntheticKey does with one event
SyntheticKeyAction feed(SyntheticButtonKeys &keys, bool down, bool repeat, uint64_t modifiers, int64_t keycode)
{
  const uint16_t button = (down && !repeat) ? syntheticKeyButton(modifiers, keycode, true) : 0;
  return keys.onKey(down, repeat, keycode, button);
}

} // namespace

void OSXSyntheticButtonTests::button_data()
{
  QTest::addColumn<quint64>("modifiers");
  QTest::addColumn<qint64>("keycode");
  QTest::addColumn<bool>("fromOptionsPlus");
  QTest::addColumn<int>("expected");

  QTest::newRow("Command+Left") << quint64(kSyntheticCommand) << qint64(kLeft) << true << 4;
  QTest::newRow("Command+Right") << quint64(kSyntheticCommand) << qint64(kRight) << true << 5;
  // bits outside the four modifiers (caps lock, device-dependent bits) do not matter
  QTest::newRow("Command+Left, other bits") << quint64(kSyntheticCommand | 0x00010000 | 0x08) << qint64(kLeft) << true << 4;
  QTest::newRow("Command+Shift+Left") << quint64(kSyntheticCommand | kSyntheticShift) << qint64(kLeft) << true << 0;
  QTest::newRow("Command+Control+Right") << quint64(kSyntheticCommand | kSyntheticControl) << qint64(kRight) << true << 0;
  QTest::newRow("Command+Option+Left") << quint64(kSyntheticCommand | kSyntheticAlternate) << qint64(kLeft) << true << 0;
  QTest::newRow("Left alone") << quint64(0) << qint64(kLeft) << true << 0;
  QTest::newRow("Control+Left") << quint64(kSyntheticControl) << qint64(kLeft) << true << 0;
  QTest::newRow("Command+Left, other program") << quint64(kSyntheticCommand) << qint64(kLeft) << false << 0;
  QTest::newRow("Command+Right, other program") << quint64(kSyntheticCommand) << qint64(kRight) << false << 0;
  QTest::newRow("Command+Up") << quint64(kSyntheticCommand) << qint64(kUpArrow) << true << 0;
  QTest::newRow("Command+A") << quint64(kSyntheticCommand) << qint64(kKeyA) << true << 0;
}

void OSXSyntheticButtonTests::button()
{
  QFETCH(quint64, modifiers);
  QFETCH(qint64, keycode);
  QFETCH(bool, fromOptionsPlus);
  QFETCH(int, expected);

  QCOMPARE(int(syntheticKeyButton(modifiers, keycode, fromOptionsPlus)), expected);
}

void OSXSyntheticButtonTests::click_thenReleaseIsSwallowed()
{
  SyntheticButtonKeys keys;
  QCOMPARE(feed(keys, true, false, kSyntheticCommand, kLeft), SyntheticKeyAction::Click);
  QCOMPARE(feed(keys, false, false, kSyntheticCommand, kLeft), SyntheticKeyAction::Swallow);
  QVERIFY(keys.empty());
}

void OSXSyntheticButtonTests::click_releaseWithoutCommandIsSwallowed()
{
  // the bug this fixes: the release no longer shows Command
  SyntheticButtonKeys keys;
  QCOMPARE(feed(keys, true, false, kSyntheticCommand, kRight), SyntheticKeyAction::Click);
  QCOMPARE(feed(keys, false, false, 0, kRight), SyntheticKeyAction::Swallow);
  QVERIFY(keys.empty());
  // a second release (none was pressed) is an ordinary key event again
  QCOMPARE(feed(keys, false, false, 0, kRight), SyntheticKeyAction::Key);
}

void OSXSyntheticButtonTests::click_autoRepeatIsSwallowed()
{
  SyntheticButtonKeys keys;
  QCOMPARE(feed(keys, true, false, kSyntheticCommand, kLeft), SyntheticKeyAction::Click);
  QCOMPARE(feed(keys, true, true, kSyntheticCommand, kLeft), SyntheticKeyAction::Swallow);
  QCOMPARE(feed(keys, true, true, 0, kLeft), SyntheticKeyAction::Swallow);
  QCOMPARE(feed(keys, false, false, 0, kLeft), SyntheticKeyAction::Swallow);
  QVERIFY(keys.empty());
}

void OSXSyntheticButtonTests::click_eachPressClicksAgain()
{
  SyntheticButtonKeys keys;
  for (int i = 0; i < 3; ++i) {
    QCOMPARE(feed(keys, true, false, kSyntheticCommand, kLeft), SyntheticKeyAction::Click);
    QCOMPARE(feed(keys, false, false, kSyntheticCommand, kLeft), SyntheticKeyAction::Swallow);
  }
  // a press whose release was never seen (it went to macOS) does not block the next one
  QCOMPARE(feed(keys, true, false, kSyntheticCommand, kLeft), SyntheticKeyAction::Click);
  QCOMPARE(feed(keys, true, false, kSyntheticCommand, kLeft), SyntheticKeyAction::Click);
  // back and forward are independent
  QCOMPARE(feed(keys, true, false, kSyntheticCommand, kRight), SyntheticKeyAction::Click);
  QCOMPARE(feed(keys, false, false, 0, kLeft), SyntheticKeyAction::Swallow);
  QCOMPARE(feed(keys, false, false, 0, kRight), SyntheticKeyAction::Swallow);
  QVERIFY(keys.empty());
}

void OSXSyntheticButtonTests::ordinaryKey_isNotTouched()
{
  SyntheticButtonKeys keys;
  // Left with no modifiers, with auto-repeat
  QCOMPARE(feed(keys, true, false, 0, kLeft), SyntheticKeyAction::Key);
  QCOMPARE(feed(keys, true, true, 0, kLeft), SyntheticKeyAction::Key);
  QCOMPARE(feed(keys, false, false, 0, kLeft), SyntheticKeyAction::Key);
  // Command+Shift+Left (select to line start)
  QCOMPARE(feed(keys, true, false, kSyntheticCommand | kSyntheticShift, kLeft), SyntheticKeyAction::Key);
  QCOMPARE(feed(keys, false, false, kSyntheticCommand | kSyntheticShift, kLeft), SyntheticKeyAction::Key);
  QVERIFY(keys.empty());
}

void OSXSyntheticButtonTests::ordinaryPressOfSameKey_takesItsReleaseBack()
{
  SyntheticButtonKeys keys;
  QCOMPARE(feed(keys, true, false, kSyntheticCommand, kLeft), SyntheticKeyAction::Click);
  // the same key pressed anew as an ordinary key before the release was seen
  QCOMPARE(feed(keys, true, false, 0, kLeft), SyntheticKeyAction::Key);
  QCOMPARE(feed(keys, false, false, 0, kLeft), SyntheticKeyAction::Key);
}

void OSXSyntheticButtonTests::clear_forgetsKeys()
{
  SyntheticButtonKeys keys;
  QCOMPARE(feed(keys, true, false, kSyntheticCommand, kLeft), SyntheticKeyAction::Click);
  QVERIFY(!keys.empty());
  keys.clear();
  QVERIFY(keys.empty());
  QCOMPARE(feed(keys, false, false, 0, kLeft), SyntheticKeyAction::Key);
}

QTEST_MAIN(OSXSyntheticButtonTests)
