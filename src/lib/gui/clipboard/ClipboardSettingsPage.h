/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

// fork: the Clipboard tab of the settings dialog (clipboard/* settings)

#pragma once

#include <QWidget>

class QCheckBox;
class QComboBox;
class QLineEdit;
class QSpinBox;

namespace deskflow::gui::clipboard {

class ClipboardSettingsPage : public QWidget
{
  Q_OBJECT
public:
  explicit ClipboardSettingsPage(QWidget *parent = nullptr);

  void load();
  void save() const;
  void loadDefaults();
  bool isModified() const;
  bool isDefault() const;

  //! Where Maccy keeps its history on this Mac
  static QString maccyDatabase();

Q_SIGNALS:
  void modified();
  void importMaccy(const QString &path);

private:
  QSpinBox *m_size;
  QLineEdit *m_hotkey;
  QCheckBox *m_pasteByDefault;
  QComboBox *m_searchMode;
  QLineEdit *m_ignore;
};

} // namespace deskflow::gui::clipboard
