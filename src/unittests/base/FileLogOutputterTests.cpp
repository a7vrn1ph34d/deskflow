/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "FileLogOutputterTests.h"

#include <QFile>
#include <QFileInfo>
#include <QTest>

void FileLogOutputterTests::init()
{
  QVERIFY(m_dir.isValid());
  m_fileName = m_dir.filePath(QStringLiteral("deskflow.log"));
  QFile::remove(m_fileName);
  for (int n = 1; n <= s_keep + 1; ++n)
    QFile::remove(rotatedFileName(n));
}

QString FileLogOutputterTests::rotatedFileName(int n) const
{
  return QStringLiteral("%1.%2").arg(m_fileName).arg(n);
}

QString FileLogOutputterTests::readAll(const QString &fileName)
{
  QFile file(fileName);
  if (!file.open(QFile::ReadOnly))
    return {};
  return QString::fromUtf8(file.readAll());
}

void FileLogOutputterTests::growLogPastSizeLimit(FileLogOutputter &outputter, const QString &marker)
{
  const QString padding(s_paddingSize, QLatin1Char('x'));

  QVERIFY(outputter.write(LogLevel::Level::Info, marker));

  // rotating renames the live log away, so its absence is what ends the loop
  for (int i = 0; i < s_maxPaddingWrites && QFileInfo::exists(m_fileName); ++i)
    QVERIFY(outputter.write(LogLevel::Level::Info, padding));
}

void FileLogOutputterTests::write_multipleMessages_appendsEachLine()
{
  FileLogOutputter outputter(m_fileName, s_sizeLimit, s_keep);

  QVERIFY(outputter.write(LogLevel::Level::Info, QStringLiteral("first")));
  QVERIFY(outputter.write(LogLevel::Level::Info, QStringLiteral("second")));

  QCOMPARE(readAll(m_fileName), QStringLiteral("first\nsecond\n"));
}

void FileLogOutputterTests::write_sizeLimitExceeded_preservesPreviousLog()
{
  FileLogOutputter outputter(m_fileName, s_sizeLimit, s_keep);

  growLogPastSizeLimit(outputter, QStringLiteral("oldest entry"));

  QVERIFY2(QFileInfo::exists(rotatedFileName()), "log was discarded instead of rotated");
  QVERIFY(readAll(rotatedFileName()).startsWith(QStringLiteral("oldest entry\n")));

  QVERIFY(outputter.write(LogLevel::Level::Info, QStringLiteral("after rotating")));
  QCOMPARE(readAll(m_fileName), QStringLiteral("after rotating\n"));
}

void FileLogOutputterTests::write_rotatedLogExists_shiftsIt()
{
  FileLogOutputter outputter(m_fileName, s_sizeLimit, s_keep);

  growLogPastSizeLimit(outputter, QStringLiteral("first batch"));
  QVERIFY(readAll(rotatedFileName(1)).startsWith(QStringLiteral("first batch\n")));

  growLogPastSizeLimit(outputter, QStringLiteral("second batch"));
  QVERIFY(readAll(rotatedFileName(1)).startsWith(QStringLiteral("second batch\n")));
  QVERIFY(readAll(rotatedFileName(2)).startsWith(QStringLiteral("first batch\n")));
}

void FileLogOutputterTests::write_moreRotationsThanKept_dropsOldest()
{
  FileLogOutputter outputter(m_fileName, s_sizeLimit, s_keep);

  growLogPastSizeLimit(outputter, QStringLiteral("first batch"));
  growLogPastSizeLimit(outputter, QStringLiteral("second batch"));
  growLogPastSizeLimit(outputter, QStringLiteral("third batch"));

  QVERIFY(readAll(rotatedFileName(1)).startsWith(QStringLiteral("third batch\n")));
  QVERIFY(readAll(rotatedFileName(2)).startsWith(QStringLiteral("second batch\n")));
  QVERIFY(!QFileInfo::exists(rotatedFileName(3)));
}

QTEST_MAIN(FileLogOutputterTests)
