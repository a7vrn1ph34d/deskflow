/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

// fork (2026-12-14): the server's light/dark appearance as a state file on the
// client (kOptionServerAppearance, see OptionTypes.h).
//
// While a client is connected to a server that shares its appearance, the file
//   $XDG_RUNTIME_DIR/deskflow/server-appearance
// holds one line, "light" or "dark". It is replaced atomically (written to a
// temporary file in the same directory, then renamed) and removed when the
// client disconnects or exits. Deskflow does not change the desktop's own
// appearance: whatever does that (on intel-macbook-pro the HomeLab
// homelab-dark-style service) watches this file; no file means "no server to
// follow".
//
// A test client (DESKFLOW_TEST_DEVICES=1, runs next to the real one) uses
// server-appearance.deskflow-test instead, and no instance ever removes a file
// it did not write itself, except for its own leftover at startup.
//
// When the client does not get to exit (ServerAppearanceSignalGuard below):
// deskflow-core's Qt main thread does not block SIGTERM, SIGINT, SIGHUP and
// SIGUSR2, so a signal sent to the process (pkill, the GUI going away) ends it
// by the default action and none of Deskflow's cleanup runs. With
// removeOnTerminatingSignal(true) the file is still removed in that case.
// Not covered: SIGKILL, a crash, power loss. Then the file stays until the next
// client starts (removeLeftover()).

#include "deskflow/OptionTypes.h"

#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

#include <unistd.h>

namespace deskflow {

//! Removes one file when a signal ends the process.
/*!
Process-wide, because signal handlers are. arm() remembers a path; from the
first arm() on, a handler sits on every signal of kSignals whose disposition was
still the default one (a signal somebody ignores or handles is left alone). The
handler does only async-signal-safe things: when armed it unlinks the path, then
raises the signal again. It was installed with SA_RESETHAND, so the default
action now ends the process, with the same wait status as without the handler.

kSignals are the signals the core's signal thread waits for
(ArchMultithreadPosix.cpp, setSignalSet). That thread takes them with sigwait(),
which does not run handlers, so the normal exit (signal thread -> quit event ->
cleanup) is not changed. Signal masks are not touched.
*/
class ServerAppearanceSignalGuard
{
public:
  static constexpr int kSignals[] = {SIGHUP, SIGINT, SIGTERM, SIGUSR2};

  //! From now on a terminating signal removes \p path. False when the path
  //! does not fit the buffer (nothing is armed then).
  static bool arm(const char *path)
  {
    const size_t length = std::strlen(path);
    if (length == 0 || length >= sizeof(s_path)) {
      s_armed.store(0);
      return false;
    }
    // a client always arms the same path; only then the buffer is never
    // written while a handler in another thread may read it
    if (std::strcmp(s_path, path) != 0) {
      s_armed.store(0);
      std::memcpy(s_path, path, length + 1);
    }
    s_armed.store(1);
    install();
    return true;
  }

  //! The file at \p path is no longer ours: a signal leaves it alone.
  static void disarm(const char *path)
  {
    if (std::strcmp(s_path, path) == 0) {
      s_armed.store(0);
    }
  }

  static bool isArmed()
  {
    return s_armed.load() != 0;
  }

private:
  static void install()
  {
    if (s_installed) {
      return;
    }
    s_installed = true;
    for (const int signal : kSignals) {
      struct sigaction current{};
      if (::sigaction(signal, nullptr, &current) != 0 || (current.sa_flags & SA_SIGINFO) != 0 ||
          current.sa_handler != SIG_DFL) {
        continue;
      }
      struct sigaction action{};
      action.sa_handler = &ServerAppearanceSignalGuard::onSignal;
      sigemptyset(&action.sa_mask);
      action.sa_flags = SA_RESETHAND;
      ::sigaction(signal, &action, nullptr);
    }
  }

  // async-signal-safe only: a lock-free atomic, unlink(), raise()
  static void onSignal(int signal)
  {
    const int savedErrno = errno;
    if (s_armed.load() != 0) {
      ::unlink(s_path);
    }
    errno = savedErrno;
    // blocked while this handler runs, delivered when it returns: the
    // disposition is the default again (SA_RESETHAND), so the process ends
    ::raise(signal);
  }

  static_assert(std::atomic<int>::is_always_lock_free);
  inline static std::atomic<int> s_armed{0};
  inline static char s_path[4096] = {};
  inline static bool s_installed = false;
};

class ServerAppearanceFile
{
public:
  //! \p directory holds the file (created with mode 0700 when missing); empty
  //! means there is nowhere to write, and every call does nothing.
  ServerAppearanceFile(std::filesystem::path directory, bool testInstance)
      : m_directory(std::move(directory)),
        m_path(m_directory.empty() ? std::filesystem::path() : m_directory / fileName(testInstance))
  {
    // do nothing
  }

  //! "$XDG_RUNTIME_DIR/deskflow", or empty when XDG_RUNTIME_DIR is not set
  static std::filesystem::path defaultDirectory()
  {
    const char *runtimeDir = std::getenv("XDG_RUNTIME_DIR");
    if (runtimeDir == nullptr || *runtimeDir == '\0') {
      return {};
    }
    return std::filesystem::path(runtimeDir) / "deskflow";
  }

  static const char *fileName(bool testInstance)
  {
    return testInstance ? "server-appearance.deskflow-test" : "server-appearance";
  }

  //! The line written for \p appearance, or nullptr when it is not light or dark
  static const char *text(uint32_t appearance)
  {
    switch (appearance) {
    case kServerAppearanceLight:
      return "light";
    case kServerAppearanceDark:
      return "dark";
    default:
      return nullptr;
    }
  }

  bool isUsable() const
  {
    return !m_path.empty();
  }

  const std::filesystem::path &path() const
  {
    return m_path;
  }

  //! True while the file on disk was written by this object
  bool wrote() const
  {
    return m_wrote;
  }

  //! On: once the file is written, a signal that ends the process removes it
  //! too (ServerAppearanceSignalGuard). Off by default; for the one object of
  //! a client process.
  void removeOnTerminatingSignal(bool on)
  {
    m_signalGuard = on;
  }

  //! Removes a file left behind by an earlier run (call once at startup,
  //! before anything is written).
  void removeLeftover()
  {
    if (!isUsable()) {
      return;
    }
    disarmSignalGuard();
    std::error_code ec;
    std::filesystem::remove(m_path, ec);
    m_wrote = false;
  }

  //! Writes "light" or "dark". Any other value revokes instead (see revoke()).
  //! Returns true when the file now holds the value.
  bool write(uint32_t appearance)
  {
    const char *line = text(appearance);
    if (line == nullptr) {
      revoke();
      return false;
    }
    if (!isUsable()) {
      return false;
    }

    std::error_code ec;
    if (std::filesystem::create_directory(m_directory, ec)) {
      std::filesystem::permissions(m_directory, std::filesystem::perms::owner_all, ec);
    }

    // same directory, so the rename is atomic; the pid keeps a test client and
    // the real client from sharing a temporary file
    auto temporary = m_path;
    temporary += ".tmp." + std::to_string(static_cast<long long>(::getpid()));
    {
      std::ofstream out(temporary, std::ios::out | std::ios::trunc | std::ios::binary);
      out << line << '\n';
      out.close();
      if (!out) {
        std::filesystem::remove(temporary, ec);
        return false;
      }
    }
    std::filesystem::rename(temporary, m_path, ec);
    if (ec) {
      std::error_code ignored;
      std::filesystem::remove(temporary, ignored);
      return false;
    }
    m_wrote = true;
    if (m_signalGuard) {
      ServerAppearanceSignalGuard::arm(m_path.c_str());
    }
    return true;
  }

  //! Removes the file, but only when this object wrote it. Returns true when
  //! there was something of ours to revoke.
  bool revoke()
  {
    if (!m_wrote) {
      return false;
    }
    m_wrote = false;
    // first not ours for the signal handler, then gone: a signal in between
    // leaves the file, it never removes one that is no longer this object's
    disarmSignalGuard();
    std::error_code ec;
    std::filesystem::remove(m_path, ec);
    return true;
  }

private:
  void disarmSignalGuard() const
  {
    if (m_signalGuard) {
      ServerAppearanceSignalGuard::disarm(m_path.c_str());
    }
  }

  std::filesystem::path m_directory;
  std::filesystem::path m_path;
  bool m_wrote = false;
  bool m_signalGuard = false;
};

} // namespace deskflow
