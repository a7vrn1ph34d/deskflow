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

#include <csignal>
#include <fstream>

#include <sys/wait.h>
#include <unistd.h>

using deskflow::ServerAppearanceFile;
using deskflow::ServerAppearanceSignalGuard;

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

// exit codes of the forked children below
enum : int
{
  kChildOk = 0,
  kChildWriteFailed = 3,
  kChildSurvived = 4,
  kChildWrongDisposition = 5,
  kChildFileGone = 6
};

//! Runs \p body in a forked child and returns its wait status (-1: no child).
//! The child starts like deskflow-core: the guard's signals with their default
//! disposition (QtTest has its own handlers on them) and not blocked. It never
//! returns into the test: it ends by a signal or by _exit().
template <typename Body> int inChild(Body body)
{
  const pid_t pid = ::fork();
  if (pid == 0) {
    sigset_t set;
    sigemptyset(&set);
    for (const int signal : ServerAppearanceSignalGuard::kSignals) {
      ::signal(signal, SIG_DFL);
      sigaddset(&set, signal);
    }
    ::sigprocmask(SIG_UNBLOCK, &set, nullptr);
    body();
    ::_exit(kChildSurvived);
  }
  int status = -1;
  if (pid < 0 || ::waitpid(pid, &status, 0) != pid) {
    return -1;
  }
  return status;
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

void ServerAppearanceFileTests::signalGuard_offByDefault()
{
  RuntimeDir dir;
  ServerAppearanceFile file(dir.directory(), false);
  QVERIFY(file.write(kServerAppearanceLight));
  QVERIFY(!ServerAppearanceSignalGuard::isArmed());
}

void ServerAppearanceFileTests::signal_removesFileAndEndsProcess_data()
{
  QTest::addColumn<int>("signal");
  QTest::newRow("SIGTERM") << SIGTERM;
  QTest::newRow("SIGINT") << SIGINT;
  QTest::newRow("SIGHUP") << SIGHUP;
  QTest::newRow("SIGUSR2") << SIGUSR2;
}

void ServerAppearanceFileTests::signal_removesFileAndEndsProcess()
{
  QFETCH(int, signal);
  RuntimeDir dir;
  QVERIFY(dir.tmp.isValid());
  const auto directory = dir.directory();

  const int status = inChild([&directory, signal] {
    ServerAppearanceFile file(directory, false);
    file.removeOnTerminatingSignal(true);
    if (!file.write(kServerAppearanceDark) || ::access(file.path().c_str(), F_OK) != 0) {
      ::_exit(kChildWriteFailed);
    }
    ::raise(signal);
  });

  // ended by the signal itself, as without the handler, and the file is gone
  QVERIFY2(WIFSIGNALED(status), qPrintable(QStringLiteral("wait status %1").arg(status)));
  QCOMPARE(WTERMSIG(status), signal);
  QCOMPARE(contents(dir.realPath()), QByteArray("<missing>"));
  QCOMPARE(dir.entries(), QStringList());
}

void ServerAppearanceFileTests::signal_leavesFileWithoutGuard()
{
  RuntimeDir dir;
  const auto directory = dir.directory();

  const int status = inChild([&directory] {
    ServerAppearanceFile file(directory, false);
    if (!file.write(kServerAppearanceLight)) {
      ::_exit(kChildWriteFailed);
    }
    ::raise(SIGTERM);
  });

  QVERIFY(WIFSIGNALED(status));
  QCOMPARE(WTERMSIG(status), SIGTERM);
  QCOMPARE(contents(dir.realPath()), QByteArray("light\n"));
}

void ServerAppearanceFileTests::signal_leavesFileAfterRevoke()
{
  RuntimeDir dir;
  const auto directory = dir.directory();

  // revoked, then somebody else puts a file at the same path: not ours any more
  const int status = inChild([&directory] {
    ServerAppearanceFile file(directory, false);
    file.removeOnTerminatingSignal(true);
    if (!file.write(kServerAppearanceLight) || !file.revoke() || ::access(file.path().c_str(), F_OK) == 0) {
      ::_exit(kChildWriteFailed);
    }
    {
      std::ofstream other(file.path(), std::ios::binary);
      other << "dark\n";
    }
    ::raise(SIGTERM);
  });

  QVERIFY(WIFSIGNALED(status));
  QCOMPARE(WTERMSIG(status), SIGTERM);
  QCOMPARE(contents(dir.realPath()), QByteArray("dark\n"));
}

void ServerAppearanceFileTests::signal_keepsOtherDispositions()
{
  RuntimeDir dir;
  const auto directory = dir.directory();

  // SIGHUP is ignored (as under nohup): it stays ignored, the others get the handler
  const int status = inChild([&directory] {
    ::signal(SIGHUP, SIG_IGN);
    ServerAppearanceFile file(directory, false);
    file.removeOnTerminatingSignal(true);
    if (!file.write(kServerAppearanceLight)) {
      ::_exit(kChildWriteFailed);
    }
    struct sigaction hup{};
    struct sigaction term{};
    ::sigaction(SIGHUP, nullptr, &hup);
    ::sigaction(SIGTERM, nullptr, &term);
    if (hup.sa_handler != SIG_IGN || term.sa_handler == SIG_DFL || term.sa_handler == SIG_IGN) {
      ::_exit(kChildWrongDisposition);
    }
    ::raise(SIGHUP);
    ::_exit(::access(file.path().c_str(), F_OK) == 0 ? kChildOk : kChildFileGone);
  });

  QVERIFY2(WIFEXITED(status), qPrintable(QStringLiteral("wait status %1").arg(status)));
  QCOMPARE(WEXITSTATUS(status), static_cast<int>(kChildOk));
  QCOMPARE(contents(dir.realPath()), QByteArray("light\n"));
}

QTEST_MAIN(ServerAppearanceFileTests)
