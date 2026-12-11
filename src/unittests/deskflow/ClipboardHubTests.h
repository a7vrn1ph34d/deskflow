/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "base/Log.h"

#include <QTest>

class ClipboardHubTests : public QObject
{
  Q_OBJECT
private Q_SLOTS:
  void initTestCase();
  void localItemGoesToEveryPeer();
  void peerItemIsWrittenLocallyAndForwarded();
  void repeatsAndEchoesAreDropped();
  void oversizedItemKeepsText();
  void newPeerGetsCurrentItem();
  void pasteItemIsUrgent();
  void localTransientItemStaysHere();
  void recorderSeesAcceptedItems();
  void onConnectKeepsTheNewerItem();

private:
  Log m_log;
};
