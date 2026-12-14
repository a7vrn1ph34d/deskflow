/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "ServerAppearanceFileTests.h"

#include "deskflow/ServerAppearanceFile.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

using deskflow::ServerAppearanceFile;

namespace {

// a fresh "$XDG_RUNTIME_DIR": the files go into <it>/deskflow
struct RuntimeDir
{
  QTemporaryDir tmp;

  std::filesystem::path directory() const
  {
    return std::filesystem::path(tmp.path().toStdString()) / "deskflow";
  }
  QString realPath() const
  {
    return tmp.path() + "/deskflow/server-appearance";
  }
  QString testPath() const
  {
    return tmp.path() + "/deskflow/server-appearance.deskflow-test";
  }
  QStringList entries() const
  {
    return QDir(tmp.path() + "/deskflow").entryList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot, QDir::Name);
  }
};

QByteArray contents(const QString &path)
{
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly)) {
    return "<missing>";
  }
  return file.readAll();
}

void put(const QString &path, const QByteArray &data)
{
  QDir().mkpath(QFileInfo(path).path());
  QFile file(path);
  QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
  file.write(data);
}

} // namespace

void ServerAppearanceFileTests::write_lightAndDark()
{
  RuntimeDir dir;
  QVERIFY(dir.tmp.isValid());
  ServerAppearanceFile file(dir.directory(), false);
  QVERIFY(file.isUsable());
  QVERIFY(!file.wrote());

  QVERIFY(file.write(kServerAppearanceLight));
  QCOMPARE(contents(dir.realPath()), QByteArray("light\n"));
  QVERIFY(file.wrote());

  QVERIFY(file.write(kServerAppearanceDark));
  QCOMPARE(contents(dir.realPath()), QByteArray("dark\n"));
}

void ServerAppearanceFileTests::write_replacesAndLeavesNoTemporaryFile()
{
  RuntimeDir dir;
  ServerAppearanceFile file(dir.directory(), false);
  for (int i = 0; i < 5; ++i) {
    QVERIFY(file.write(i % 2 ? kServerAppearanceLight : kServerAppearanceDark));
  }
  QCOMPARE(contents(dir.realPath()), QByteArray("dark\n"));
  QCOMPARE(dir.entries(), QStringList{"server-appearance"});
}

void ServerAppearanceFileTests::write_createsDirectoryOwnerOnly()
{
  RuntimeDir dir;
  QVERIFY(!QFileInfo::exists(dir.tmp.path() + "/deskflow"));
  ServerAppearanceFile file(dir.directory(), false);
  QVERIFY(file.write(kServerAppearanceDark));

  const auto perms = std::filesystem::status(dir.directory()).permissions();
  QCOMPARE(perms & std::filesystem::perms::mask, std::filesystem::perms::owner_all);
}

void ServerAppearanceFileTests::write_otherValueRevokes()
{
  RuntimeDir dir;
  ServerAppearanceFile file(dir.directory(), false);
  QVERIFY(file.write(kServerAppearanceDark));

  QVERIFY(!file.write(kServerAppearanceUnknown));
  QVERIFY(!QFileInfo::exists(dir.realPath()));
  QVERIFY(!file.wrote());

  QVERIFY(file.write(kServerAppearanceLight));
  QVERIFY(!file.write(3));
  QVERIFY(!QFileInfo::exists(dir.realPath()));

  // nothing of ours there: another value does not remove someone else's file
  put(dir.realPath(), "dark\n");
  QVERIFY(!file.write(7));
  QCOMPARE(contents(dir.realPath()), QByteArray("dark\n"));
}

void ServerAppearanceFileTests::revoke_removesOwnFile()
{
  RuntimeDir dir;
  ServerAppearanceFile file(dir.directory(), false);
  QVERIFY(file.write(kServerAppearanceDark));

  QVERIFY(file.revoke());
  QVERIFY(!QFileInfo::exists(dir.realPath()));
  QVERIFY(!file.wrote());
  // and only once
  QVERIFY(!file.revoke());
}

void ServerAppearanceFileTests::revoke_leavesFileItDidNotWrite()
{
  RuntimeDir dir;
  put(dir.realPath(), "dark\n");

  // e.g. another instance wrote it: this one never did
  ServerAppearanceFile file(dir.directory(), false);
  QVERIFY(!file.revoke());
  QCOMPARE(contents(dir.realPath()), QByteArray("dark\n"));
}

void ServerAppearanceFileTests::removeLeftover_removesOwnPathOnly()
{
  RuntimeDir dir;
  put(dir.realPath(), "dark\n");
  put(dir.testPath(), "light\n");

  ServerAppearanceFile testFile(dir.directory(), true);
  testFile.removeLeftover();
  QVERIFY(!QFileInfo::exists(dir.testPath()));
  QCOMPARE(contents(dir.realPath()), QByteArray("dark\n"));

  put(dir.testPath(), "light\n");
  ServerAppearanceFile realFile(dir.directory(), false);
  realFile.removeLeftover();
  QVERIFY(!QFileInfo::exists(dir.realPath()));
  QCOMPARE(contents(dir.testPath()), QByteArray("light\n"));

  // nothing there, no directory: no error
  RuntimeDir empty;
  ServerAppearanceFile none(empty.directory(), false);
  none.removeLeftover();
  QVERIFY(!QFileInfo::exists(empty.tmp.path() + "/deskflow"));
}

void ServerAppearanceFileTests::testInstance_usesItsOwnFile()
{
  RuntimeDir dir;
  ServerAppearanceFile realFile(dir.directory(), false);
  ServerAppearanceFile testFile(dir.directory(), true);
  QVERIFY(realFile.path() != testFile.path());

  QVERIFY(realFile.write(kServerAppearanceLight));
  QVERIFY(testFile.write(kServerAppearanceDark));
  QCOMPARE(contents(dir.realPath()), QByteArray("light\n"));
  QCOMPARE(contents(dir.testPath()), QByteArray("dark\n"));

  // the test client going away (or being told another value) leaves the real file alone
  QVERIFY(!testFile.write(kServerAppearanceUnknown));
  QVERIFY(!testFile.revoke());
  QVERIFY(!QFileInfo::exists(dir.testPath()));
  QCOMPARE(contents(dir.realPath()), QByteArray("light\n"));

  QVERIFY(testFile.write(kServerAppearanceDark));
  QVERIFY(testFile.revoke());
  QCOMPARE(contents(dir.realPath()), QByteArray("light\n"));
  QCOMPARE(dir.entries(), QStringList{"server-appearance"});
}

void ServerAppearanceFileTests::noDirectory_doesNothing()
{
  ServerAppearanceFile file(std::filesystem::path(), false);
  QVERIFY(!file.isUsable());
  QVERIFY(!file.write(kServerAppearanceDark));
  QVERIFY(!file.wrote());
  QVERIFY(!file.revoke());
  file.removeLeftover();
}

void ServerAppearanceFileTests::defaultDirectory_followsXdgRuntimeDir()
{
  const QByteArray saved = qgetenv("XDG_RUNTIME_DIR");
  const bool wasSet = qEnvironmentVariableIsSet("XDG_RUNTIME_DIR");

  qputenv("XDG_RUNTIME_DIR", "/run/user/1000");
  QCOMPARE(ServerAppearanceFile::defaultDirectory(), std::filesystem::path("/run/user/1000/deskflow"));
  qputenv("XDG_RUNTIME_DIR", "");
  QVERIFY(ServerAppearanceFile::defaultDirectory().empty());
  qunsetenv("XDG_RUNTIME_DIR");
  QVERIFY(ServerAppearanceFile::defaultDirectory().empty());

  if (wasSet) {
    qputenv("XDG_RUNTIME_DIR", saved);
  }
}

QTEST_MAIN(ServerAppearanceFileTests)
