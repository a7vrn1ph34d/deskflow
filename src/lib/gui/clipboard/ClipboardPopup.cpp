/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "ClipboardPopup.h"

#include "HistoryModel.h"
#include "PasteTarget.h"

#include "common/Settings.h"

#include <QApplication>
#include <QClipboard>
#include <QCursor>
#include <QDateTime>
#include <QGuiApplication>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMessageBox>
#include <QPainter>
#include <QScreen>
#include <QStyledItemDelegate>
#include <QTextLayout>
#include <QTimer>
#include <QVBoxLayout>

namespace deskflow::gui::clipboard {

namespace {

constexpr int kRowHeight = 24;
constexpr int kImageMaxHeight = 40;
constexpr int kImageMaxWidth = 340;
constexpr int kPadding = 8;
constexpr int kShownTitleChars = 500;
constexpr int kSearchDelayMs = 200;
constexpr int kPasteTimeoutMs = 3000;
constexpr int kPreviewWidth = 400;

enum Roles
{
  RoleEntry = Qt::UserRole + 1,
  RoleRanges,
  RoleHint
};

#ifdef Q_OS_MACOS
// Qt on macOS: ControlModifier is ⌘, MetaModifier is ⌃
constexpr Qt::KeyboardModifiers kCommand = Qt::ControlModifier;
constexpr Qt::KeyboardModifier kControl = Qt::MetaModifier;
const QString kCommandSign = QStringLiteral("⌘");
#else
// Linux: ⌘ of a Mac keyboard arrives as Super; Ctrl+digit works too
constexpr Qt::KeyboardModifiers kCommand = Qt::MetaModifier | Qt::ControlModifier;
constexpr Qt::KeyboardModifier kControl = Qt::ControlModifier;
const QString kCommandSign = QStringLiteral("Ctrl+");
#endif

bool hasCommand(Qt::KeyboardModifiers m)
{
  return (m & kCommand) != 0;
}

//! Maccy's special symbols: the title on one line, edges visible
QString shownTitle(const QString &title)
{
  QString s = title.left(kShownTitleChars);
  s.replace('\n', QChar(0x23CE)).replace('\t', QChar(0x21E5));
  for (int i = 0; i < s.size() && s[i] == ' '; ++i)
    s[i] = QChar(0x00B7);
  for (int i = static_cast<int>(s.size()) - 1; i >= 0 && s[i] == ' '; --i)
    s[i] = QChar(0x00B7);
  return s;
}

QString humanBytes(qint64 bytes)
{
  return QLocale().formattedDataSize(bytes);
}

QString when(qint64 ms)
{
  return QLocale().toString(QDateTime::fromMSecsSinceEpoch(ms), QLocale::ShortFormat);
}

class RowDelegate : public QStyledItemDelegate
{
public:
  RowDelegate(HistoryModel *model, QObject *parent) : QStyledItemDelegate(parent), m_model(model)
  {
  }

  QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override
  {
    const auto *e = entry(index);
    if (e != nullptr && e->isImage()) {
      const auto size = e->thumb.size().scaled(kImageMaxWidth, kImageMaxHeight, Qt::KeepAspectRatio);
      return {option.rect.width(), std::min(size.height(), e->thumb.height()) + 8};
    }
    return {option.rect.width(), kRowHeight};
  }

  void paint(QPainter *p, const QStyleOptionViewItem &option, const QModelIndex &index) const override
  {
    const auto *e = entry(index);
    if (e == nullptr)
      return;
    p->save();
    const bool selected = (option.state & QStyle::State_Selected) != 0;
    QRect r = option.rect.adjusted(4, 1, -4, -1);
    if (selected) {
      QColor accent = option.palette.color(QPalette::Highlight);
      accent.setAlphaF(0.8f);
      p->setRenderHint(QPainter::Antialiasing);
      p->setPen(Qt::NoPen);
      p->setBrush(accent);
      p->drawRoundedRect(r, 5, 5);
    }
    const QColor text = selected ? QColor(Qt::white) : option.palette.color(QPalette::Text);
    const QColor dim = selected ? QColor(255, 255, 255, 200) : option.palette.color(QPalette::PlaceholderText);

    // the shortcut hint on the right
    const auto hint = index.data(RoleHint).toString();
    int right = r.right() - kPadding;
    if (!hint.isEmpty()) {
      const int w = option.fontMetrics.horizontalAdvance(hint);
      p->setPen(dim);
      p->drawText(QRect(right - w, r.top(), w, r.height()), Qt::AlignVCenter | Qt::AlignRight, hint);
      right -= w + kPadding;
    }
    int left = r.left() + kPadding;
    if (!e->hasContent) {
      // only the other computer has it: fetched when chosen
      const QString mark = QStringLiteral("⇄ ");
      p->setPen(dim);
      p->drawText(QRect(left, r.top(), r.width(), r.height()), Qt::AlignVCenter | Qt::AlignLeft, mark);
      left += option.fontMetrics.horizontalAdvance(mark);
    }

    if (e->isImage()) {
      const QSize size = e->thumb.size().scaled(
          std::min(kImageMaxWidth, right - left), std::min(kImageMaxHeight, e->thumb.height()), Qt::KeepAspectRatio
      );
      const QRect target(left, r.top() + (r.height() - size.height()) / 2, size.width(), size.height());
      p->setRenderHint(QPainter::SmoothPixmapTransform);
      p->drawImage(target, e->thumb);
      p->restore();
      return;
    }

    // title: one line, elided in the middle, matches in bold
    const QString full = shownTitle(e->title);
    const int width = std::max(0, right - left);
    const QString elided = option.fontMetrics.elidedText(full, Qt::ElideMiddle, width);
    QList<QTextLayout::FormatRange> formats;
    const auto ranges = index.data(RoleRanges).value<HistorySearch::Ranges>();
    if (!ranges.isEmpty()) {
      // map positions in the full title to the elided one (prefix … suffix)
      const auto ellipsis = elided.indexOf(QChar(0x2026));
      const bool cut = elided != full && ellipsis >= 0;
      const int prefix = cut ? static_cast<int>(ellipsis) : static_cast<int>(full.size());
      const int suffix = cut ? static_cast<int>(elided.size() - ellipsis - 1) : 0;
      const int suffixStart = static_cast<int>(full.size()) - suffix;
      QTextCharFormat bold;
      bold.setFontWeight(QFont::Bold);
      for (const auto &[first, last] : ranges) {
        for (int i = first; i <= last && i < full.size(); ++i) {
          int at = -1;
          if (i < prefix)
            at = i;
          else if (cut && i >= suffixStart)
            at = prefix + 1 + (i - suffixStart);
          if (at >= 0)
            formats.append({at, 1, bold});
        }
      }
    }
    QTextLayout layout(elided, option.font);
    layout.setFormats(formats);
    layout.beginLayout();
    QTextLine line = layout.createLine();
    line.setLineWidth(width + 50); // bold is a little wider than the elided measure
    layout.endLayout();
    p->setPen(text);
    p->setClipRect(QRect(left, r.top(), width, r.height()));
    layout.draw(p, QPointF(left, r.top() + (r.height() - line.height()) / 2.0));
    p->restore();
  }

private:
  const HistoryEntry *entry(const QModelIndex &index) const
  {
    const int i = index.data(RoleEntry).toInt();
    const auto &entries = m_model->entries();
    return i >= 0 && i < entries.size() ? &entries[i] : nullptr;
  }

  HistoryModel *m_model;
};

} // namespace

ClipboardPopup::ClipboardPopup(HistoryModel *model, QWidget *parent)
    : QWidget(parent, Qt::Window | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint),
      m_model(model),
      m_search(new QLineEdit(this)),
      m_list(new QListWidget(this)),
      m_preview(new QLabel(this)),
      m_footer(new QLabel(this)),
      m_searchTimer(new QTimer(this)),
      m_pasteTimeout(new QTimer(this))
{
  setWindowTitle(tr("Clipboard history"));
  setAttribute(Qt::WA_DeleteOnClose, false);

  m_search->setPlaceholderText(tr("Type to search…"));
  m_search->setClearButtonEnabled(false);
  m_search->installEventFilter(this);
  m_search->setFrame(false);

  m_list->setItemDelegate(new RowDelegate(m_model, m_list));
  m_list->setFrameShape(QFrame::NoFrame);
  m_list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  m_list->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
  m_list->setMouseTracking(true);
  m_list->setFocusPolicy(Qt::NoFocus);
  m_list->setUniformItemSizes(false);
  m_list->viewport()->installEventFilter(this);

  m_preview->setWordWrap(true);
  m_preview->setAlignment(Qt::AlignTop | Qt::AlignLeft);
  m_preview->setTextInteractionFlags(Qt::NoTextInteraction);
  m_preview->setFixedWidth(kPreviewWidth);
  m_preview->setMargin(kPadding);
  m_preview->hide();

  m_footer->setText(
#ifdef Q_OS_MACOS
      tr("↩ copy · ⌥↩ paste · ⌥⇧↩ plain · ⌥⌫ delete · ⌥P pin · ⌃Space preview · ⌘, settings")
#else
      // same words as the row hints: Alt+ and Ctrl+, not the Mac signs
      tr("Enter copy · Alt+Enter paste · Alt+Shift+Enter plain · Alt+Backspace delete · Alt+P pin · "
         "Ctrl+Space preview · Ctrl+, settings")
#endif
  );
  m_footer->setForegroundRole(QPalette::PlaceholderText);
  auto font = m_footer->font();
  font.setPointSizeF(font.pointSizeF() * 0.85);
  m_footer->setFont(font);
  m_footer->setMargin(4);
  m_footer->setWordWrap(true);

  auto *column = new QVBoxLayout;
  column->setContentsMargins(0, 0, 0, 0);
  column->setSpacing(0);
  column->addWidget(m_search);
  column->addWidget(m_list, 1);
  column->addWidget(m_footer);
  auto *row = new QHBoxLayout(this);
  row->setContentsMargins(4, 4, 4, 4);
  row->setSpacing(4);
  row->addLayout(column, 1);
  row->addWidget(m_preview);

  m_searchTimer->setSingleShot(true);
  m_searchTimer->setInterval(kSearchDelayMs);
  connect(m_searchTimer, &QTimer::timeout, this, &ClipboardPopup::refilter);
  connect(m_search, &QLineEdit::textChanged, this, [this] { m_searchTimer->start(); });

  connect(m_list, &QListWidget::itemEntered, this, [this](QListWidgetItem *item) {
    if (!m_keyboardNavigating)
      m_list->setCurrentItem(item);
  });
  connect(m_list, &QListWidget::currentRowChanged, this, [this] { updatePreview(); });
  connect(m_list, &QListWidget::itemClicked, this, [this](QListWidgetItem *item) {
    chooseRow(m_list->row(item), QGuiApplication::keyboardModifiers());
  });

  connect(m_model, &HistoryModel::changed, this, [this] {
    if (isVisible())
      rebuild();
  });

  m_pasteTimeout->setSingleShot(true);
  m_pasteTimeout->setInterval(kPasteTimeoutMs);
  connect(m_pasteTimeout, &QTimer::timeout, this, [this] { finishPaste(true); });
  connect(qApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
    if (state != Qt::ApplicationActive && !m_pasteId.isEmpty() && !isVisible()) {
      m_focusGone = true;
      tryLinuxPaste();
    }
  });
}

ClipboardPopup::~ClipboardPopup() = default;

void ClipboardPopup::toggle()
{
  if (isVisible())
    dismiss();
  else
    open();
}

void ClipboardPopup::open()
{
  finishPaste(true);
  paste::rememberFrontmost();
  m_model->reloadIfStale();
  m_search->clear();
  m_searchTimer->stop();
  m_keyboardNavigating = true;
  m_previewOn = false;
  m_preview->hide();
  rebuild();
  placeAtCursor();
  show();
  raise();
  activateWindow();
  m_search->setFocus();
}

void ClipboardPopup::dismiss()
{
  if (!isVisible())
    return;
  hide();
  m_search->clear();
  m_previewOn = false;
  m_preview->hide();
  // macOS: back to the app the popup opened over (a paste waits for it)
  paste::restoreFrontmost();
}

void ClipboardPopup::rebuild()
{
  refilter();
}

void ClipboardPopup::refilter()
{
  const auto &entries = m_model->entries();
  const auto mode =
      HistorySearch::modeFromString(Settings::value(Settings::Clipboard::SearchMode).toString());
  const auto query = m_search->text();

  // pinned and the rest are searched apart; pinned stay on top
  QStringList pinnedTitles;
  QStringList otherTitles;
  QList<int> pinnedIndex;
  QList<int> otherIndex;
  for (int i = 0; i < entries.size(); ++i) {
    if (entries[i].pinned) {
      pinnedTitles << entries[i].title;
      pinnedIndex << i;
    } else {
      otherTitles << entries[i].title;
      otherIndex << i;
    }
  }
  m_rows.clear();
  for (const auto &r : HistorySearch::search(pinnedTitles, query, mode))
    m_rows.append({pinnedIndex[r.index], r.ranges});
  for (const auto &r : HistorySearch::search(otherTitles, query, mode))
    m_rows.append({otherIndex[r.index], r.ranges});

  m_list->clear();
  for (const auto &row : m_rows) {
    auto *item = new QListWidgetItem(m_list);
    item->setData(RoleEntry, row.entry);
    item->setData(RoleRanges, QVariant::fromValue(row.ranges));
  }
  updateHints(QGuiApplication::keyboardModifiers());

  if (query.isEmpty()) {
    const int first = firstUnpinnedRow();
    select(first >= 0 ? first : 0);
  } else {
    select(0);
  }
  resizeToContent();
}

int ClipboardPopup::firstUnpinnedRow() const
{
  const auto &entries = m_model->entries();
  for (int i = 0; i < m_rows.size(); ++i) {
    if (!entries[m_rows[i].entry].pinned)
      return i;
  }
  return -1;
}

void ClipboardPopup::updateHints(Qt::KeyboardModifiers modifiers)
{
  const auto &entries = m_model->entries();
  const bool alt = (modifiers & Qt::AltModifier) != 0;
  const bool shift = (modifiers & Qt::ShiftModifier) != 0;
#ifdef Q_OS_MACOS
  const QString prefix = alt ? (shift ? QStringLiteral("⌥⇧") : QStringLiteral("⌥")) : kCommandSign;
#else
  const QString prefix = alt ? (shift ? QStringLiteral("Alt+Shift+") : QStringLiteral("Alt+")) : kCommandSign;
#endif
  int number = 0;
  for (int i = 0; i < m_rows.size(); ++i) {
    QString hint;
    if (entries[m_rows[i].entry].pinned)
      hint = QStringLiteral("★");
    else if (number < 9)
      hint = prefix + QString::number(++number);
    m_list->item(i)->setData(RoleHint, hint);
  }
}

void ClipboardPopup::resizeToContent()
{
  const auto maxSize = Settings::value(Settings::Clipboard::PopupSize).toSize();
  int listHeight = 0;
  for (int i = 0; i < m_list->count(); ++i)
    listHeight += m_list->sizeHintForRow(i);
  listHeight = std::max(listHeight, 3 * kRowHeight) + 2;
  const int chrome = m_search->sizeHint().height() + m_footer->sizeHint().height() + 8;
  const int height = std::min(maxSize.height(), listHeight + chrome);
  const int width = maxSize.width() + (m_previewOn ? kPreviewWidth + 4 : 0);
  const QPoint topLeft = pos();
  resize(width, height);
  if (isVisible())
    move(topLeft); // grows downwards, the top edge stays
}

void ClipboardPopup::placeAtCursor()
{
  const auto maxSize = Settings::value(Settings::Clipboard::PopupSize).toSize();
  const QPoint cursor = QCursor::pos();
  const QScreen *screen = QGuiApplication::screenAt(cursor);
  if (screen == nullptr)
    screen = QGuiApplication::primaryScreen();
  const QRect area = screen->availableGeometry();
  QRect frame(cursor, QSize(width(), std::max(height(), maxSize.height() / 4)));
  // inside the screen the cursor is on
  if (frame.right() > area.right())
    frame.moveRight(area.right());
  if (frame.bottom() > area.bottom())
    frame.moveBottom(area.bottom());
  frame.moveLeft(std::max(frame.left(), area.left()));
  frame.moveTop(std::max(frame.top(), area.top()));
  move(frame.topLeft());
}

void ClipboardPopup::select(int row)
{
  if (m_list->count() == 0)
    return;
  row = std::clamp(row, 0, m_list->count() - 1);
  m_list->setCurrentRow(row);
  m_list->scrollToItem(m_list->item(row));
}

void ClipboardPopup::moveSelection(int delta)
{
  m_keyboardNavigating = true;
  select(m_list->currentRow() + delta);
}

const HistoryEntry *ClipboardPopup::selectedEntry() const
{
  const int row = m_list->currentRow();
  if (row < 0 || row >= m_rows.size())
    return nullptr;
  return &m_model->entries()[m_rows[row].entry];
}

int ClipboardPopup::actionFor(Qt::KeyboardModifiers m) const
{
  const bool command = hasCommand(m);
  const bool alt = (m & Qt::AltModifier) != 0;
  const bool shift = (m & Qt::ShiftModifier) != 0;
  if (!Settings::value(Settings::Clipboard::PasteByDefault).toBool()) {
    if (!alt && !shift)
      return Copy; // ↩ or ⌘↩
    if (alt && !shift && !command)
      return Paste;
    if (alt && shift && !command)
      return PastePlain;
  } else {
    if (!alt && !shift)
      return Paste; // ↩ or ⌘↩
    if (alt && !shift && !command)
      return Copy;
    if (command && shift && !alt)
      return PastePlain;
  }
  return -1;
}

void ClipboardPopup::chooseRow(int row, Qt::KeyboardModifiers modifiers)
{
  if (row < 0 || row >= m_rows.size())
    return;
  const int action = actionFor(modifiers & ~Qt::KeypadModifier);
  if (action < 0)
    return;
  const auto id = m_model->entries()[m_rows[row].entry].id;
  if (action != Copy) {
    m_pasteId = id;
    m_pasteReady = false;
    m_focusGone = false;
    m_pasteTimeout->start();
  }
  Q_EMIT choose(id, action);

  if (action != Copy && !paste::postsKeysItself() &&
      (QGuiApplication::queryKeyboardModifiers() & ~Qt::KeypadModifier) != Qt::NoModifier) {
    // Linux: Ctrl+V pressed while ⌥ is still down would be Ctrl+Alt+V;
    // close once the keys are up (this window still sees them)
    m_hideWhenKeysUp = true;
    return;
  }
  dismiss();
}

void ClipboardPopup::keyReleaseEvent(QKeyEvent *event)
{
  handleRelease(event);
  QWidget::keyReleaseEvent(event);
}

void ClipboardPopup::handleRelease(QKeyEvent *event)
{
  if (m_hideWhenKeysUp && (event->modifiers() & ~Qt::KeypadModifier) == Qt::NoModifier) {
    m_hideWhenKeysUp = false;
    dismiss();
    return;
  }
  updateHints(event->modifiers());
}

void ClipboardPopup::chooseSearchText()
{
  // nothing matches: the search text itself becomes a copy (Maccy does this)
  const auto text = m_search->text();
  if (text.isEmpty())
    return;
  QApplication::clipboard()->setText(text);
  dismiss();
}

void ClipboardPopup::onReady(const QString &id, int mode)
{
  if (id != m_pasteId || mode == Copy)
    return;
  m_pasteReady = true;
  if (paste::postsKeysItself()) {
    paste::pasteIntoFrontmost([this](bool) { finishPaste(false); });
    return;
  }
  tryLinuxPaste();
}

void ClipboardPopup::tryLinuxPaste()
{
  if (m_pasteId.isEmpty() || !m_pasteReady || !m_focusGone || isVisible())
    return;
  Q_EMIT pasteKeyRequested();
  finishPaste(false);
}

void ClipboardPopup::onFailed(const QString &id)
{
  if (id == m_pasteId)
    finishPaste(true);
  qWarning("clipboard history: entry %s could not be fetched from the other computer", qPrintable(id.left(12)));
}

void ClipboardPopup::finishPaste(bool cancelled)
{
  if (cancelled && !m_pasteId.isEmpty())
    qInfo("clipboard history: paste of %s cancelled", qPrintable(m_pasteId.left(12)));
  m_pasteId.clear();
  m_pasteReady = false;
  m_focusGone = false;
  m_hideWhenKeysUp = false;
  m_pasteTimeout->stop();
}

void ClipboardPopup::deleteSelected()
{
  const auto *e = selectedEntry();
  if (e == nullptr)
    return;
  const int row = m_list->currentRow();
  Q_EMIT removeEntry(e->id);
  // shown at once; the core's reload follows
  m_rows.removeAt(row);
  delete m_list->takeItem(row);
  updateHints(QGuiApplication::keyboardModifiers());
  select(row);
  resizeToContent();
}

void ClipboardPopup::togglePinSelected()
{
  const auto *e = selectedEntry();
  if (e == nullptr)
    return;
  Q_EMIT pinEntry(e->id, !e->pinned);
  m_search->clear();
}

void ClipboardPopup::clear(bool includePinned)
{
  m_dialogOpen = true;
  const auto answer = QMessageBox::question(
      this, tr("Clear the clipboard history"),
      includePinned ? tr("Remove every entry, pinned ones too, on both computers?")
                    : tr("Remove every entry that is not pinned, on both computers?")
  );
  m_dialogOpen = false;
  if (answer == QMessageBox::Yes) {
    Q_EMIT clearHistory(includePinned);
    dismiss();
  } else {
    activateWindow();
    m_search->setFocus();
  }
}

void ClipboardPopup::togglePreview()
{
  m_previewOn = !m_previewOn;
  m_preview->setVisible(m_previewOn);
  updatePreview();
  resizeToContent();
}

void ClipboardPopup::updatePreview()
{
  if (!m_previewOn)
    return;
  const auto *e = selectedEntry();
  if (e == nullptr) {
    m_preview->clear();
    return;
  }
  QString info = e->isImage() ? QString() : e->title.left(10000).toHtmlEscaped().replace('\n', "<br>");
  info += QStringLiteral("<hr><small>");
  if (e->isImage())
    info += tr("Image %1×%2 (thumbnail)<br>").arg(e->thumb.width()).arg(e->thumb.height());
  info += tr("Size: %1<br>").arg(humanBytes(e->bytes));
  info += tr("Copied on: %1<br>").arg(e->sources.join(QStringLiteral(", ")).toHtmlEscaped());
  info += tr("First copied: %1<br>").arg(when(e->firstCopied));
  info += tr("Last copied: %1<br>").arg(when(e->lastCopied));
  info += tr("Copies: %1").arg(e->copies);
  if (!e->hasContent)
    info += tr("<br>Kept on the other computer; fetched when chosen");
  info += QStringLiteral("</small>");
  if (e->isImage()) {
    m_preview->setText(QString());
    QPixmap pixmap = QPixmap::fromImage(e->thumb);
    // the picture over the text: a label shows one or the other, so the
    // details go into the tooltip
    m_preview->setPixmap(pixmap.scaled(kPreviewWidth - 2 * kPadding, height() - 2 * kPadding, Qt::KeepAspectRatio));
    m_preview->setToolTip(info);
  } else {
    m_preview->setTextFormat(Qt::RichText);
    m_preview->setText(info);
  }
}

bool ClipboardPopup::eventFilter(QObject *watched, QEvent *event)
{
  if (watched == m_search && event->type() == QEvent::KeyPress) {
    if (handleKey(static_cast<QKeyEvent *>(event)))
      return true;
  } else if (watched == m_search && event->type() == QEvent::KeyRelease) {
    handleRelease(static_cast<QKeyEvent *>(event));
  } else if (watched == m_search && event->type() == QEvent::InputMethod) {
    m_composing = !static_cast<QInputMethodEvent *>(event)->preeditString().isEmpty();
  } else if (watched == m_list->viewport() && event->type() == QEvent::MouseMove) {
    m_keyboardNavigating = false;
  }
  return QWidget::eventFilter(watched, event);
}

bool ClipboardPopup::handleKey(QKeyEvent *event)
{
  const auto m = event->modifiers() & ~Qt::KeypadModifier;
  const int key = event->key();
  const bool command = hasCommand(m);
  const bool alt = (m & Qt::AltModifier) != 0;
  const bool shift = (m & Qt::ShiftModifier) != 0;
  const bool control = (m & kControl) != 0;
  updateHints(m);

  // keys of an input method still composing belong to it
  if (m_composing)
    return false;

  // positions, not characters: ⌥P is π on a Mac, ⌥1 is ¡
  const quint32 native = event->nativeVirtualKey();
  auto is = [&](int qtKey, char letter) {
    if (key == qtKey)
      return true;
#ifdef Q_OS_MACOS
    Q_UNUSED(letter)
    return false;
#else
    return native == static_cast<quint32>(letter) || native == static_cast<quint32>(letter - 'a' + 'A');
#endif
  };
#ifdef Q_OS_MACOS
  // macOS virtual key codes of the letters and digits used with ⌥
  auto macIs = [&](quint32 code) { return native == code; };
  const bool keyP = key == Qt::Key_P || macIs(35);
  int digit = (key >= Qt::Key_1 && key <= Qt::Key_9) ? key - Qt::Key_0 : 0;
  static const quint32 kDigitCodes[] = {18, 19, 20, 21, 23, 22, 26, 28, 25};
  for (int i = 0; i < 9 && digit == 0; ++i) {
    if (native == kDigitCodes[i] && (alt || command))
      digit = i + 1;
  }
#else
  const bool keyP = is(Qt::Key_P, 'p');
  int digit = (key >= Qt::Key_1 && key <= Qt::Key_9) ? key - Qt::Key_0 : 0;
  if (digit == 0 && native >= '1' && native <= '9')
    digit = static_cast<int>(native - '0');
#endif

  switch (key) {
  case Qt::Key_Escape:
    dismiss();
    return true;
  case Qt::Key_Down:
    if (command || alt) {
      m_keyboardNavigating = true;
      select(m_list->count() - 1);
    } else {
      moveSelection(1);
    }
    return true;
  case Qt::Key_Up:
    if (command || alt) {
      m_keyboardNavigating = true;
      select(0);
    } else {
      moveSelection(-1);
    }
    return true;
  case Qt::Key_PageDown:
    select(m_list->count() - 1);
    return true;
  case Qt::Key_PageUp:
    select(0);
    return true;
  case Qt::Key_Return:
  case Qt::Key_Enter:
    if (m_searchTimer->isActive()) {
      m_searchTimer->stop();
      refilter();
    }
    if (m_list->currentRow() < 0 || m_rows.isEmpty())
      chooseSearchText();
    else
      chooseRow(m_list->currentRow(), m);
    return true;
  case Qt::Key_Backspace:
    if (command && alt) {
      clear(shift);
      return true;
    }
    if (alt && !command) {
      deleteSelected();
      return true;
    }
    return false;
  case Qt::Key_Space:
    if (control) {
      togglePreview();
      return true;
    }
    return false;
  case Qt::Key_Comma:
    if (command) {
      dismiss();
      Q_EMIT openSettings();
      return true;
    }
    return false;
  default:
    break;
  }

  if (control && !alt) {
    if (is(Qt::Key_N, 'n') || is(Qt::Key_J, 'j')) {
      moveSelection(1);
      return true;
    }
    if (is(Qt::Key_P, 'p') || is(Qt::Key_K, 'k')) {
      moveSelection(-1);
      return true;
    }
    if (is(Qt::Key_U, 'u')) {
      m_search->clear();
      return true;
    }
    if (is(Qt::Key_H, 'h')) {
      m_search->backspace();
      return true;
    }
    if (is(Qt::Key_W, 'w')) {
      m_search->cursorWordBackward(true);
      m_search->del();
      return true;
    }
  }
  if (alt && !command && !shift && keyP) {
    togglePinSelected();
    return true;
  }
  if (digit > 0 && (command || alt)) {
    int number = 0;
    const auto &entries = m_model->entries();
    for (int i = 0; i < m_rows.size(); ++i) {
      if (entries[m_rows[i].entry].pinned)
        continue;
      if (++number == digit) {
        chooseRow(i, m);
        return true;
      }
    }
    return true;
  }
  // nothing else with ⌘ or ⌥ goes into the search
  if (command || (alt && event->text().isEmpty()))
    return true;
  return false;
}

void ClipboardPopup::changeEvent(QEvent *event)
{
  if (event->type() == QEvent::ActivationChange && isVisible() && !isActiveWindow() && !m_dialogOpen) {
    // clicked elsewhere
    if (QApplication::activeModalWidget() == nullptr)
      dismiss();
  }
  QWidget::changeEvent(event);
}

} // namespace deskflow::gui::clipboard
