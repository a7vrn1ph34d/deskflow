/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "ClipboardPopup.h"

#include "HistoryModel.h"
#include "PasteTarget.h"
#include "PopupWindow.h"

#include "common/Settings.h"

#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QEnterEvent>
#include <QFrame>
#include <QGuiApplication>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMouseEvent>
#include <QLocale>
#include <QMessageBox>
#include <QPainter>
#include <QStyledItemDelegate>
#include <QTextLayout>
#include <QTimer>
#include <QVBoxLayout>

#include <functional>

namespace deskflow::gui::clipboard {

namespace {

// Maccy's metrics (Popup.swift, ListItemView.swift, SearchFieldView.swift;
// the row height and corner radius are in PopupWindow): the list is inset by
// 5, text by 10 from the row's edges, thumbnails at most 340 x 40 with 5 above
// and below, the search field 23 high
constexpr int kImageMaxHeight = 40;
constexpr int kImageMaxWidth = 340;
constexpr int kImagePadding = 5;
constexpr int kPadding = 10;
constexpr int kInset = 5;
constexpr int kSearchHeight = 23;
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

//! ListItemView: the selection is the accent colour at 80%, rounded
void paintSelection(QPainter *p, const QRect &r, const QPalette &palette)
{
  QColor accent = palette.color(QPalette::Highlight);
  accent.setAlphaF(0.8f);
  p->save();
  p->setRenderHint(QPainter::Antialiasing);
  p->setPen(Qt::NoPen);
  p->setBrush(accent);
  p->drawRoundedRect(r, popup::cornerRadius(), popup::cornerRadius());
  p->restore();
}

//! SearchFieldView: a rounded field filled with 10% of the text colour, a
//! magnifying glass on the left
class SearchBox : public QWidget
{
public:
  SearchBox(QLineEdit *edit, QWidget *parent) : QWidget(parent)
  {
    setFixedHeight(kSearchHeight);
    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(5 + 11 + 4, 0, 5, 0);
    layout->addWidget(edit);
  }

protected:
  void paintEvent(QPaintEvent *) override
  {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    QColor fill = palette().color(QPalette::Text);
    fill.setAlphaF(0.1f);
    p.setPen(Qt::NoPen);
    p.setBrush(fill);
    p.drawRoundedRect(rect(), popup::cornerRadius(), popup::cornerRadius());
    // the magnifying glass, 11 x 11, at 80%
    QColor glass = palette().color(QPalette::Text);
    glass.setAlphaF(0.8f);
    QPen pen(glass, 1.4);
    pen.setCapStyle(Qt::RoundCap);
    p.setPen(pen);
    p.setBrush(Qt::NoBrush);
    const QRectF box(5, (height() - 11) / 2.0, 11, 11);
    const QRectF lens(box.left(), box.top(), 8, 8);
    p.drawEllipse(lens);
    p.drawLine(QPointF(lens.right() - 1, lens.bottom() - 1), box.bottomRight());
  }
};

} // namespace

//! FooterItemView: a row of the footer, with its shortcut on the right
class FooterRow : public QWidget
{
public:
  FooterRow(std::function<void()> action, QWidget *parent) : QWidget(parent), m_action(std::move(action))
  {
    setFixedHeight(popup::rowHeight());
    setMouseTracking(true);
  }

  //! called when the pointer starts selecting this row (the list then lets go of its selection)
  void onHover(std::function<void()> hovered)
  {
    m_hovered = std::move(hovered);
  }

  //! the row is selected only after the pointer moves over it, not when the popup opens under a resting pointer
  void setHot(bool hot)
  {
    if (m_hot == hot)
      return;
    m_hot = hot;
    update();
  }

  void set(const QString &title, const QString &shortcut)
  {
    m_title = title;
    m_shortcut = shortcut;
    update();
  }

protected:
  void paintEvent(QPaintEvent *) override
  {
    QPainter p(this);
    const bool selected = m_hot;
    if (selected)
      paintSelection(&p, rect(), palette());
    const QColor text = selected ? QColor(Qt::white) : palette().color(QPalette::Text);
    QColor dim = text;
    dim.setAlphaF(0.7f);
    const QRect inner = rect().adjusted(kPadding, 0, -kPadding, 0);
    p.setPen(dim);
    p.drawText(inner, Qt::AlignVCenter | Qt::AlignRight, m_shortcut);
    p.setPen(text);
    p.drawText(inner, Qt::AlignVCenter | Qt::AlignLeft, m_title);
  }

  void mouseReleaseEvent(QMouseEvent *event) override
  {
    if (rect().contains(event->position().toPoint()) && m_action)
      m_action();
  }

  void mouseMoveEvent(QMouseEvent *) override
  {
    if (!m_hot) {
      setHot(true);
      if (m_hovered)
        m_hovered();
    }
  }

  void leaveEvent(QEvent *) override
  {
    setHot(false);
  }

private:
  std::function<void()> m_action;
  std::function<void()> m_hovered;
  bool m_hot = false;
  QString m_title;
  QString m_shortcut;
};

namespace {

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
      return {option.rect.width(), std::min(size.height(), e->thumb.height()) + 2 * kImagePadding};
    }
    return {option.rect.width(), popup::rowHeight()};
  }

  void paint(QPainter *p, const QStyleOptionViewItem &option, const QModelIndex &index) const override
  {
    const auto *e = entry(index);
    if (e == nullptr)
      return;
    p->save();
    const bool selected = (option.state & QStyle::State_Selected) != 0;
    const QRect r = option.rect;
    if (selected)
      paintSelection(p, r, option.palette);
    const QColor text = selected ? QColor(Qt::white) : option.palette.color(QPalette::Text);
    // KeyboardShortcutView: the shortcut at 70% of the text's opacity
    QColor dim = text;
    dim.setAlphaF(0.7f);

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
    : QWidget(parent, popup::flags()),
      m_model(model),
      m_search(new QLineEdit(this)),
      m_list(new QListWidget(this)),
      m_preview(new QLabel(this)),
      m_header(new QWidget(this)),
      m_footer(new QWidget(this)),
      m_clearRow(nullptr),
      m_settingsRow(nullptr),
      m_searchTimer(new QTimer(this)),
      m_pasteTimeout(new QTimer(this))
{
  setWindowTitle(tr("Clipboard history"));
  setAttribute(Qt::WA_DeleteOnClose, false);

  m_search->setPlaceholderText(tr("Type to search..."));
  m_search->setClearButtonEnabled(true);
  m_search->installEventFilter(this);
  m_search->setFrame(false);
  m_search->setAttribute(Qt::WA_MacShowFocusRect, false);
  m_search->setStyleSheet(QStringLiteral("QLineEdit { background: transparent; border: none; }"));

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

  // HeaderView + ListHeaderView: the name, then the search field
  auto *title = new QLabel(QStringLiteral("Deskflow"), m_header);
  title->setForegroundRole(QPalette::PlaceholderText);
  auto *header = new QHBoxLayout(m_header);
  header->setContentsMargins(10 + kInset + 5, kInset, 10 + kInset, 0);
  header->setSpacing(8);
  header->addWidget(title);
  header->addWidget(new SearchBox(m_search, m_header), 1);

  // FooterView: a divider, then rows; "Clear all" in place of "Clear" while ⇧ is down
  m_clearRow = new FooterRow([this] { clear(QGuiApplication::keyboardModifiers() & Qt::ShiftModifier); }, m_footer);
  m_settingsRow = new FooterRow(
      [this] {
        dismiss();
        Q_EMIT openSettings();
      },
      m_footer
  );
#ifdef Q_OS_MACOS
  m_settingsRow->set(tr("Settings…"), QStringLiteral("⌘,"));
#else
  m_settingsRow->set(tr("Settings…"), QStringLiteral("Ctrl+,"));
#endif
  auto *divider = new QFrame(m_footer);
  divider->setFrameShape(QFrame::HLine);
  divider->setFrameShadow(QFrame::Plain);
  divider->setForegroundRole(QPalette::Mid);
  auto *footer = new QVBoxLayout(m_footer);
  footer->setContentsMargins(0, 0, 0, kInset);
  footer->setSpacing(0);
  auto *dividerRow = new QHBoxLayout;
  dividerRow->setContentsMargins(6, 0, 6, 6);
  dividerRow->addWidget(divider);
  footer->addLayout(dividerRow);
  for (auto *row : {m_clearRow, m_settingsRow})
    row->onHover([this] { m_list->clearSelection(); });
  footer->addWidget(m_clearRow);
  footer->addWidget(m_settingsRow);

  auto *column = new QVBoxLayout;
  column->setContentsMargins(0, 0, 0, 0);
  column->setSpacing(kInset);
  column->addWidget(m_header);
  auto *body = new QVBoxLayout;
  body->setContentsMargins(kInset, 0, kInset, 0);
  body->setSpacing(0);
  body->addWidget(m_list, 1);
  body->addWidget(m_footer);
  column->addLayout(body, 1);
  auto *row = new QHBoxLayout(this);
  row->setContentsMargins(0, 0, 0, 0);
  row->setSpacing(4);
  row->addLayout(column, 1);
  row->addWidget(m_preview);

  if (popup::hasNativeBackground()) {
    // the panel's glass or vibrancy shows through
    m_list->setStyleSheet(QStringLiteral("QListWidget { background: transparent; }"));
    m_list->viewport()->setAutoFillBackground(false);
  }
  updateHints({});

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

  // last: the window is made from the widget as it is now
  popup::prepare(this, [this] { dismiss(); });
}

ClipboardPopup::~ClipboardPopup() = default;

void ClipboardPopup::toggle()
{
  if (isVisible())
    dismiss();
  else
    open();
}

void ClipboardPopup::open(const QRect &anchor)
{
  finishPaste(true);
  paste::rememberFrontmost();
  m_model->reloadIfStale();
  m_search->clear();
  m_searchTimer->stop();
  m_keyboardNavigating = true;
  m_keySeen = false;
  m_clearRow->setHot(false);
  m_settingsRow->setHot(false);
  m_previewOn = false;
  m_preview->hide();
  rebuild();
  popup::show(this, anchor);
  m_search->setFocus();
}

void ClipboardPopup::dismiss()
{
  if (!isVisible())
    return;
  popup::hide(this);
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
  // FooterView: "Clear all" while ⇧ is down too
#ifdef Q_OS_MACOS
  if (shift)
    m_clearRow->set(tr("Clear all"), QStringLiteral("⌥⇧⌘⌫"));
  else
    m_clearRow->set(tr("Clear"), QStringLiteral("⌥⌘⌫"));
#else
  if (shift)
    m_clearRow->set(tr("Clear all"), QStringLiteral("Ctrl+Alt+Shift+Backspace"));
  else
    m_clearRow->set(tr("Clear"), QStringLiteral("Ctrl+Alt+Backspace"));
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
  listHeight = std::max(listHeight, 3 * popup::rowHeight()) + 2; // Popup.minimumHeight: 3 rows
  const int chrome = m_header->sizeHint().height() + kInset + m_footer->sizeHint().height();
  const int height = std::min(maxSize.height(), listHeight + chrome);
  const int width = maxSize.width() + (m_previewOn ? kPreviewWidth + 4 : 0);
  resize(width, height);
  popup::fitToContent(this); // grows downwards, the top edge stays, inside the screen
}

void ClipboardPopup::select(int row)
{
  // one selection, as in Maccy: the list's takes it back from the footer
  m_clearRow->setHot(false);
  m_settingsRow->setHot(false);
  if (m_list->count() == 0)
    return;
  row = std::clamp(row, 0, m_list->count() - 1);
  m_list->setCurrentRow(row);
  m_list->item(row)->setSelected(true);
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
  if (row < 0 || row >= m_rows.size() || !m_list->currentItem()->isSelected())
    return nullptr; // nothing selected in the list (the footer has the selection)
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
  popup::holdOpen(true);
  const auto answer = QMessageBox::question(
      this, tr("Clear the clipboard history"),
      includePinned ? tr("Remove every entry, pinned ones too, on both computers?")
                    : tr("Remove every entry that is not pinned, on both computers?")
  );
  m_dialogOpen = false;
  popup::holdOpen(false);
  if (answer == QMessageBox::Yes) {
    Q_EMIT clearHistory(includePinned);
    dismiss();
  } else {
#ifndef Q_OS_MACOS
    activateWindow(); // macOS: the panel took the keyboard back (holdOpen)
#endif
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

  if (!m_keySeen) {
    // diagnostics: say once per opening that the keyboard reaches the popup; letters only as "a letter"
    m_keySeen = true;
    const bool letter = !event->text().isEmpty() && event->text().at(0).isPrint() && !command && !control;
    const bool modifierKey = key == Qt::Key_Shift || key == Qt::Key_Control || key == Qt::Key_Meta ||
                             key == Qt::Key_Alt || key == Qt::Key_AltGr;
    QString name;
    if (letter)
      name = QStringLiteral("a letter");
    else if (modifierKey)
      name = QKeySequence(key).toString(QKeySequence::NativeText) + QStringLiteral(" (modifier)");
    else
      name = QKeySequence(event->keyCombination()).toString(QKeySequence::NativeText);
    Q_EMIT note(QStringLiteral("keys reach the popup (first: %1)").arg(name));
  }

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
    Q_EMIT note(QStringLiteral("closed with Esc"));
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
  // macOS: the panel closes itself when it loses the keyboard
#ifndef Q_OS_MACOS
  if (event->type() == QEvent::ActivationChange && isVisible() && !isActiveWindow() && !m_dialogOpen) {
    // clicked elsewhere
    if (QApplication::activeModalWidget() == nullptr)
      dismiss();
  }
#endif
  QWidget::changeEvent(event);
}

} // namespace deskflow::gui::clipboard
