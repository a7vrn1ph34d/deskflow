/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "base/Log.h"

#include <QTemporaryDir>
#include <QTest>

class ClipboardHistoryTests : public QObject
{
  Q_OBJECT
private Q_SLOTS:
  void initTestCase();
  void copiesAreRecordedAndMerged();
  void hiddenItemsAreNotRecorded();
  void ignorePatternCoversPeersAndOlderEntries();
  void limitKeepsPinned();
  void reopenKeepsEverything();
  void peersCatchUpOnConnect();
  void deleteAndPinMadeApartReachThePeer();
  void largeContentStaysBehind();
  void titlesAndThumbnails();
  void maccyImport();
  void maccyImportDryRun();

private:
  Log m_log;
};
