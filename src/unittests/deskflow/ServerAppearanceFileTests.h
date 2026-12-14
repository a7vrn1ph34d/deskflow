/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <QTest>

class ServerAppearanceFileTests : public QObject
{
  Q_OBJECT

private Q_SLOTS:
  void write_lightAndDark();
  void write_replacesAndLeavesNoTemporaryFile();
  void write_createsDirectoryOwnerOnly();
  void write_otherValueRevokes();
  void revoke_removesOwnFile();
  void revoke_leavesFileItDidNotWrite();
  void removeLeftover_removesOwnPathOnly();
  void testInstance_usesItsOwnFile();
  void noDirectory_doesNothing();
  void defaultDirectory_followsXdgRuntimeDir();
};
