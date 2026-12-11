/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

// fork: the clipboard history popup, after Maccy's (the behaviour list is in
// research/clipboard-analysis/maccy-ui.md of the fork's notes repository).
//
// Keys (⌘ is Ctrl or Super on Linux, ⌃ is Ctrl):
//   type to search; ↑ ↓ ⌃P ⌃N ⌃K ⌃J move; ⌘↑ ⌥↑ PageUp first; ⌘↓ ⌥↓ PageDown last
//   ↩ copy (paste when "paste by default"); ⌥↩ paste; ⌥⇧↩ paste as plain text
//   ⌘1..9 / ⌥1..9 / ⌥⇧1..9 the same for the first nine entries that are not pinned
//   ⌥⌫ delete; ⌥P pin; ⌘⌥⌫ clear (⌘⌥⇧⌫ pinned too); ⌃Space preview; ⌘, settings
//   ⌃U ⌃W ⌃H edit the search; Esc closes; so does clicking elsewhere

#pragma once

#include "HistorySearch.h"

#include <QPointer>
#include <QWidget>

class QLabel;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QTimer;

namespace deskflow::gui::clipboard {

class FooterRow;
class HistoryModel;
struct HistoryEntry;

class ClipboardPopup : public QWidget
{
  Q_OBJECT
public:
  //! What choosing an entry does (the mode of the core's clipCopy)
  enum Action
  {
    Copy = 0,
    Paste = 1,
    PastePlain = 2
  };

  explicit ClipboardPopup(HistoryModel *model, QWidget *parent = nullptr);
  ~ClipboardPopup() override;

  //! The history hotkey: opens the popup, or closes it when open
  void toggle();
  //! \p anchor: macOS, open under it (the menu-bar icon) instead of at the pointer
  void open(const QRect &anchor = QRect());
  void dismiss();

  //! The core put the entry into the clipboard (clipReady)
  void onReady(const QString &id, int mode);
  //! It could not (clipFailed)
  void onFailed(const QString &id);

Q_SIGNALS:
  void choose(const QString &id, int mode);
  void removeEntry(const QString &id);
  void pinEntry(const QString &id, bool pin);
  void clearHistory(bool includePinned);
  void openSettings();
  //! Linux: the focus is back in the other window, press Ctrl+V there
  void pasteKeyRequested();
  //! a line for the core's log: whether keys reach the popup (never what was typed)
  void note(const QString &text);

protected:
  bool eventFilter(QObject *watched, QEvent *event) override;
  void changeEvent(QEvent *event) override;
  void keyReleaseEvent(QKeyEvent *event) override;

private:
  struct Row
  {
    int entry = 0; //!< index into the model's entries
    HistorySearch::Ranges ranges;
  };

  void rebuild();
  void refilter();
  void resizeToContent();
  bool handleKey(QKeyEvent *event);
  void handleRelease(QKeyEvent *event);
  void select(int row);
  void moveSelection(int delta);
  int firstUnpinnedRow() const;
  const HistoryEntry *selectedEntry() const;
  void chooseRow(int row, Qt::KeyboardModifiers modifiers);
  void chooseSearchText();
  void deleteSelected();
  void togglePinSelected();
  void clear(bool includePinned);
  void togglePreview();
  void updatePreview();
  void updateHints(Qt::KeyboardModifiers modifiers);
  int actionFor(Qt::KeyboardModifiers modifiers) const; //!< -1: none
  void finishPaste(bool cancelled);
  void tryLinuxPaste();

  HistoryModel *m_model;
  QLineEdit *m_search;
  QListWidget *m_list;
  QLabel *m_preview;
  QWidget *m_header;
  QWidget *m_footer;
  FooterRow *m_clearRow;
  FooterRow *m_settingsRow;
  QTimer *m_searchTimer;
  QList<Row> m_rows;
  bool m_keyboardNavigating = true;
  bool m_previewOn = false;
  bool m_dialogOpen = false;
  bool m_composing = false;
  bool m_keySeen = false;

  // a paste waiting for the entry to be in the clipboard and the focus to be
  // back in the other window
  QString m_pasteId;
  bool m_pasteReady = false;
  bool m_focusGone = false;
  bool m_hideWhenKeysUp = false;
  QTimer *m_pasteTimeout;
};

} // namespace deskflow::gui::clipboard
