/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <QString>
#include <QStringList>

namespace deskflow::gui::clipboard {

//! The history hotkey setting ("Shift+Alt+v", in the core's keystroke syntax) as a menu shows it:
//! on a Mac the symbols in Apple's order (⌃⌥⇧⌘V; the core's Alt is ⌘ and Super is ⌥ there,
//! Cmd and Option are accepted too), elsewhere "Shift+Super+V". Empty when there is no hotkey.
inline QString hotkeyText(const QString &setting, bool mac)
{
  QStringList parts;
  for (const auto &part : setting.split(QLatin1Char('+'), Qt::SkipEmptyParts))
    parts << part.trimmed();
  if (parts.isEmpty())
    return {};
  QString key = parts.takeLast();
  if (key.size() == 1)
    key = key.toUpper();

  if (!mac) {
    QStringList out;
    for (const auto &m : parts)
      out << m.left(1).toUpper() + m.mid(1).toLower();
    out << key;
    return out.join(QLatin1Char('+'));
  }

  bool control = false, option = false, shift = false, command = false;
  for (const auto &part : parts) {
    const auto m = part.toLower();
    if (m == QLatin1String("shift"))
      shift = true;
    else if (m == QLatin1String("control") || m == QLatin1String("ctrl"))
      control = true;
    else if (m == QLatin1String("alt") || m == QLatin1String("cmd") || m == QLatin1String("command") ||
             m == QStringLiteral("⌘"))
      command = true;
    else if (m == QLatin1String("super") || m == QLatin1String("option") || m == QLatin1String("opt") ||
             m == QStringLiteral("⌥"))
      option = true;
  }
  QString out;
  if (control)
    out += QStringLiteral("⌃");
  if (option)
    out += QStringLiteral("⌥");
  if (shift)
    out += QStringLiteral("⇧");
  if (command)
    out += QStringLiteral("⌘");
  return out + key;
}

} // namespace deskflow::gui::clipboard
