/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <QTest>

class CursorBalanceTests : public QObject
{
  Q_OBJECT

private Q_SLOTS:
  void plainLeaveEnter();
  void afterRehides_macOSResetsCount();
  void afterRehides_countStacks();
  void lateVisibility_neverMoreShowsThanHides();
  void showError_stops();
};
