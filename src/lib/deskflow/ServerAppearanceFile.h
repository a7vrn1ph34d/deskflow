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

#include "deskflow/OptionTypes.h"

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

#include <unistd.h>

namespace deskflow {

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

  //! Removes a file left behind by an earlier run (call once at startup,
  //! before anything is written).
  void removeLeftover()
  {
    if (!isUsable()) {
      return;
    }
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
    std::error_code ec;
    std::filesystem::remove(m_path, ec);
    return true;
  }

private:
  std::filesystem::path m_directory;
  std::filesystem::path m_path;
  bool m_wrote = false;
};

} // namespace deskflow
