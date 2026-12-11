/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

// fork: where the clipboard history lives. The core writes it
// (deskflow/ClipboardHistory), the GUI reads it (gui/clipboard/HistoryModel).

#pragma once

#include <QDir>
#include <QString>

namespace deskflow::clipboard {

inline QString historyDir()
{
#ifdef Q_OS_MACOS
  return QDir::homePath() + QStringLiteral("/Library/Application Support/Deskflow/clipboard");
#else
  const auto xdg = qEnvironmentVariable("XDG_DATA_HOME");
  const auto base = xdg.isEmpty() ? QDir::homePath() + QStringLiteral("/.local/share") : xdg;
  return base + QStringLiteral("/deskflow/clipboard");
#endif
}

inline QString historyDatabase(const QString &dir)
{
  return dir + QStringLiteral("/history.sqlite");
}

} // namespace deskflow::clipboard
