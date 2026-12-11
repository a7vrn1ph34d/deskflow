/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "ClipboardSettingsPage.h"

#include "common/Settings.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFileInfo>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSpinBox>
#include <QVBoxLayout>

namespace deskflow::gui::clipboard {

ClipboardSettingsPage::ClipboardSettingsPage(QWidget *parent)
    : QWidget(parent),
      m_size(new QSpinBox(this)),
      m_hotkey(new QLineEdit(this)),
      m_pasteByDefault(new QCheckBox(tr("Paste when an entry is chosen with ↩ (⌥↩ then only copies)"), this)),
      m_searchMode(new QComboBox(this)),
      m_ignore(new QLineEdit(this))
{
  m_size->setRange(1, 999);
#if defined(Q_OS_MAC)
  m_hotkey->setPlaceholderText(tr("none, e.g. Shift+Cmd+v"));
#else
  m_hotkey->setPlaceholderText(tr("none, e.g. Shift+Super+v"));
#endif
  m_hotkey->setToolTip(
      tr("Opens the clipboard history on the computer the cursor is on. Written like the server "
         "configuration's keystrokes (on a Mac, Alt is ⌘ and Super is ⌥; Cmd and Option also work). "
         "Set it on the server. Takes effect when Deskflow restarts.")
  );
  m_searchMode->addItem(tr("Fuzzy"), QStringLiteral("fuzzy"));
  m_searchMode->addItem(tr("Exact"), QStringLiteral("exact"));
  m_searchMode->addItem(tr("Regular expression"), QStringLiteral("regexp"));
  m_searchMode->addItem(tr("Mixed (exact, then regular expression, then fuzzy)"), QStringLiteral("mixed"));
  m_ignore->setPlaceholderText(tr("regular expression; matching text is not kept"));

  auto *form = new QFormLayout;
  form->addRow(tr("Entries kept (pinned ones not counted):"), m_size);
  form->addRow(tr("History hotkey:"), m_hotkey);
  form->addRow(tr("Search:"), m_searchMode);
  form->addRow(tr("Do not keep:"), m_ignore);
  form->addRow(QString(), m_pasteByDefault);

  auto *import = new QPushButton(tr("Import Maccy's history"), this);
  import->setEnabled(QFileInfo::exists(maccyDatabase()));
  import->setToolTip(maccyDatabase());
  connect(import, &QPushButton::clicked, this, [this] { Q_EMIT importMaccy(maccyDatabase()); });

  auto *note = new QLabel(
      tr("The history is kept on both computers and merged when they connect. Passwords and other "
         "content marked concealed or transient are never kept."),
      this
  );
  note->setWordWrap(true);
  note->setForegroundRole(QPalette::PlaceholderText);

  auto *layout = new QVBoxLayout(this);
  layout->addLayout(form);
  layout->addWidget(note);
  layout->addWidget(import, 0, Qt::AlignLeft);
  layout->addStretch(1);

  connect(m_size, &QSpinBox::valueChanged, this, &ClipboardSettingsPage::modified);
  connect(m_hotkey, &QLineEdit::textChanged, this, &ClipboardSettingsPage::modified);
  connect(m_pasteByDefault, &QCheckBox::toggled, this, &ClipboardSettingsPage::modified);
  connect(m_searchMode, &QComboBox::currentIndexChanged, this, &ClipboardSettingsPage::modified);
  connect(m_ignore, &QLineEdit::textChanged, this, &ClipboardSettingsPage::modified);
}

QString ClipboardSettingsPage::maccyDatabase()
{
  return QDir::homePath() +
         QStringLiteral("/Library/Containers/org.p0deje.Maccy/Data/Library/Application Support/Maccy/Storage.sqlite");
}

void ClipboardSettingsPage::load()
{
  m_size->setValue(Settings::value(Settings::Clipboard::HistorySize).toInt());
  m_hotkey->setText(Settings::value(Settings::Clipboard::HistoryHotkey).toString());
  m_pasteByDefault->setChecked(Settings::value(Settings::Clipboard::PasteByDefault).toBool());
  m_searchMode->setCurrentIndex(
      std::max(0, m_searchMode->findData(Settings::value(Settings::Clipboard::SearchMode).toString()))
  );
  m_ignore->setText(Settings::value(Settings::Clipboard::IgnorePattern).toString());
}

void ClipboardSettingsPage::loadDefaults()
{
  m_size->setValue(Settings::defaultValue(Settings::Clipboard::HistorySize).toInt());
  m_hotkey->clear();
  m_pasteByDefault->setChecked(false);
  m_searchMode->setCurrentIndex(m_searchMode->findData(QStringLiteral("fuzzy")));
  m_ignore->clear();
}

void ClipboardSettingsPage::save() const
{
  Settings::setValue(Settings::Clipboard::HistorySize, m_size->value());
  Settings::setValue(Settings::Clipboard::HistoryHotkey, m_hotkey->text().trimmed());
  Settings::setValue(Settings::Clipboard::PasteByDefault, m_pasteByDefault->isChecked());
  Settings::setValue(Settings::Clipboard::SearchMode, m_searchMode->currentData());
  Settings::setValue(Settings::Clipboard::IgnorePattern, m_ignore->text());
}

bool ClipboardSettingsPage::isModified() const
{
  return m_size->value() != Settings::value(Settings::Clipboard::HistorySize).toInt() ||
         m_hotkey->text().trimmed() != Settings::value(Settings::Clipboard::HistoryHotkey).toString() ||
         m_pasteByDefault->isChecked() != Settings::value(Settings::Clipboard::PasteByDefault).toBool() ||
         m_searchMode->currentData().toString() != Settings::value(Settings::Clipboard::SearchMode).toString() ||
         m_ignore->text() != Settings::value(Settings::Clipboard::IgnorePattern).toString();
}

bool ClipboardSettingsPage::isDefault() const
{
  return m_size->value() == Settings::defaultValue(Settings::Clipboard::HistorySize).toInt() &&
         m_hotkey->text().trimmed().isEmpty() && !m_pasteByDefault->isChecked() &&
         m_searchMode->currentData().toString() == QStringLiteral("fuzzy") && m_ignore->text().isEmpty();
}

} // namespace deskflow::gui::clipboard
