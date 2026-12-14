/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <QTest>

class OSXSyntheticButtonTests : public QObject
{
  Q_OBJECT

private Q_SLOTS:
  void button_data();
  void button();
  void click_thenReleaseIsSwallowed();
  void click_releaseWithoutCommandIsSwallowed();
  void click_autoRepeatIsSwallowed();
  void click_eachPressClicksAgain();
  void ordinaryKey_isNotTouched();
  void ordinaryPressOfSameKey_takesItsReleaseBack();
  void clear_forgetsKeys();
};
