/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025 - 2026 Chris Rizzitello <sithlord48@gmail.com>
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "LogWidget.h"

#include <gui/Logger.h>
#include <gui/StyleUtils.h>

#include <QAccessible>
#include <QAccessibleWidget>
#include <QPlainTextEdit>
#include <QScrollBar>
#include <QVBoxLayout>

namespace {
// fork: the log view tells assistive technology (screen readers, the GNOME
// magnifier) only that it is a log area, not its text. With the full text, every
// new log line made GNOME Shell query the 10000-line view through AT-SPI while the
// magnifier was on: the GUI used 40% CPU and the cursor lagged (2026-12-11).
constexpr auto kLogViewName = "deskflowLogView";
QAccessibleInterface *plainLogAccessible(const QString &, QObject *object)
{
  if (object && object->objectName() == QLatin1StringView(kLogViewName)) {
    auto *widget = qobject_cast<QWidget *>(object);
    if (widget) {
      return new QAccessibleWidget(widget, QAccessible::Grouping, QStringLiteral("Log"));
    }
  }
  return nullptr;
}
} // namespace

LogWidget::LogWidget(QWidget *parent) : QWidget{parent}, m_textLog{new QPlainTextEdit(this)}
{
  static const bool s_factory = (QAccessible::installFactory(plainLogAccessible), true);
  Q_UNUSED(s_factory)
  m_textLog->setObjectName(QLatin1StringView(kLogViewName));
  m_textLog->setReadOnly(true);
  m_textLog->setMaximumBlockCount(10000);
  m_textLog->setLineWrapMode(QPlainTextEdit::NoWrap);
  m_textLog->setFont(fixedFont());

  auto layout = new QVBoxLayout;
  layout->setContentsMargins(0, 0, 0, 0);
  layout->addWidget(m_textLog);

  setLayout(layout);

  connect(
      deskflow::gui::Logger::instance(), &deskflow::gui::Logger::newLine, m_textLog, &QPlainTextEdit::appendPlainText
  );
}

void LogWidget::appendLine(const QString &msg)
{
  m_textLog->appendPlainText(msg);
}

void LogWidget::findNext(const QString &text)
{
  if (text.isEmpty())
    return;

  if (!m_textLog->find(text)) {
    m_textLog->moveCursor(QTextCursor::Start);
    m_textLog->find(text);
  }
}

void LogWidget::findPrevious(const QString &text)
{
  if (text.isEmpty())
    return;

  if (!m_textLog->find(text, QTextDocument::FindBackward)) {
    m_textLog->moveCursor(QTextCursor::End);
    m_textLog->find(text, QTextDocument::FindBackward);
  }
}

void LogWidget::scrollToBottom() const
{
  auto sb = m_textLog->verticalScrollBar();
  sb->setValue(sb->maximum());
}
