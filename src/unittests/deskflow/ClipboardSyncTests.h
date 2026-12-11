/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "base/Log.h"

#include <QTest>

class ClipboardSyncTests : public QObject
{
  Q_OBJECT
private Q_SLOTS:
  void initTestCase();
  void windowLimitsBytesInFlight();
  void newerItemCancelsOlder();
  void unchangedItemIsNotResent();
  void urgentItemIsWrittenAtOnce();
  void echoOfReceivedItemIsNotSentBack();
  void itemRoundTripsByMime();
  void fitWithinDropsLargestNonText();
  void legacyConversion();
  void messagesAreSkippedWhenSyncIsOff();
  void copyTimeTravelsWithTheItem();

private:
  Log m_log;
};
