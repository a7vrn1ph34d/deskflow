/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <QTest>

class TextEditKeysTests : public QObject
{
  Q_OBJECT

private Q_SLOTS:
  void parse_cocoaTable_allEntries();
  void parse_badLines_skippedAndReported();
  void lookup_eitherCase_shiftOnlySingleKey();
  void chordFor_singleMacModifier();
  void keyIdFor_lettersAndFunctionKeys();
};
