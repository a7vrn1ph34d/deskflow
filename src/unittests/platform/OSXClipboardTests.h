/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025 Chris Rizzitello <sithlord48@gmail.com>
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */
#include "base/Log.h"

#include <QTest>

class OSXClipboardTests : public QObject
{
  Q_OBJECT
private Q_SLOTS:
  // Test are run in order top to bottom
  void initTestCase();
  void open();
  void singleFormat();
  void formatConvert_UTF8();

private:
  Log m_log;
  // fork: marked as a test write, so clipboard histories set to ignore homelab-… drop it
  const std::string m_testString = "homelab-selftest-deskflow test string";
};
