/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#import "gui/LinkStatusItem.h"

#import <Cocoa/Cocoa.h>
#import <QtCore/QDateTime>
#import <QtCore/QString>

namespace deskflow::gui {

class LinkStatusItem::Impl
{
public:
  Impl()
  {
    // Manual retain/release in this target: the status bar does not keep the item alive.
    m_item = [[[NSStatusBar systemStatusBar] statusItemWithLength:NSVariableStatusItemLength] retain];
    // Digits of equal width, so the item does not jitter as the number changes.
    const CGFloat size = [[NSFont menuBarFontOfSize:0] pointSize];
    m_item.button.font = [NSFont monospacedDigitSystemFontOfSize:size weight:NSFontWeightRegular];
    m_menu = [[NSMenu alloc] initWithTitle:@"Deskflow Link"];
    [m_menu setAutoenablesItems:NO];

    m_clientItem = addItem();
    m_roundTripItem = addItem();
    m_unsentItem = addItem();
    m_stallItem = addItem();
    m_retransItem = addItem();
    [m_item setMenu:m_menu];

    setNoClients();
  }

  ~Impl()
  {
    if (m_item != nil) {
      [[NSStatusBar systemStatusBar] removeStatusItem:m_item];
      [m_item release];
      m_item = nil;
    }
    if (m_menu != nil) {
      [m_menu release];
      m_menu = nil;
    }
  }

  void update(const ::deskflow::LinkStatusLine &status)
  {
    [m_clientItem setTitle:toNSString(QStringLiteral("Client: %1").arg(QString::fromStdString(status.clientName)))];

    [m_roundTripItem
        setTitle:toNSString(QStringLiteral("Round trip %1 ms (avg %2 ms)")
                                .arg(status.rttcur)
                                .arg(status.srtt))];
    [m_unsentItem setTitle:toNSString(QStringLiteral("Unsent on this Mac: %1 B").arg(status.unacked))];
    [m_retransItem setTitle:toNSString(
                                QStringLiteral("Retransmits: %1 in the last second").arg(status.retransDelta)
                            )];

    if (status.lastStallAtSec > 0) {
      const auto when = QDateTime::fromSecsSinceEpoch(status.lastStallAtSec).toString(QStringLiteral("HH:mm:ss"));
      const auto seconds = QString::number(status.lastStallMs / 1000.0, 'f', 1);
      [m_stallItem setTitle:toNSString(QStringLiteral("Last stall: %1, %2 s").arg(when, seconds))];
    } else {
      [m_stallItem setTitle:@"No stall yet"];
    }

    NSColor *color = nil;
    if (status.level == ::deskflow::LinkLatencyLevel::Slow) {
      color = [NSColor systemOrangeColor];
    } else if (status.level == ::deskflow::LinkLatencyLevel::Stall) {
      color = [NSColor systemRedColor];
    }
    setTitle(QStringLiteral("%1 ms").arg(status.delayMs), color);
  }

  void setNoClients()
  {
    setTitle(QStringLiteral("–"), nil);
    [m_clientItem setTitle:@"Client: none"];
    [m_roundTripItem setTitle:@"–"];
    [m_unsentItem setTitle:@"–"];
    [m_stallItem setTitle:@"No stall yet"];
    [m_retransItem setTitle:@"–"];
  }

private:
  NSMenuItem *addItem()
  {
    auto *item = [[NSMenuItem alloc] initWithTitle:@"" action:nil keyEquivalent:@""];
    [item setEnabled:NO];
    [m_menu addItem:item];
    [item release]; // the menu retains it
    return item;
  }

  static NSString *toNSString(const QString &text)
  {
    return text.toNSString();
  }

  void setTitle(const QString &title, NSColor *color)
  {
    NSString *text = toNSString(title);
    if (color == nil) {
      // a plain title also replaces any earlier coloured one
      [m_item.button setTitle:text];
    } else {
      NSDictionary *attributes = @{NSForegroundColorAttributeName : color, NSFontAttributeName : m_item.button.font};
      auto *attributed = [[NSMutableAttributedString alloc] initWithString:text attributes:attributes];
      [m_item.button setAttributedTitle:attributed];
      [attributed release];
    }
  }

  NSStatusItem *m_item = nil;
  NSMenu *m_menu = nil;
  NSMenuItem *m_clientItem = nil;
  NSMenuItem *m_roundTripItem = nil;
  NSMenuItem *m_unsentItem = nil;
  NSMenuItem *m_stallItem = nil;
  NSMenuItem *m_retransItem = nil;
};

LinkStatusItem::LinkStatusItem() : m_impl(std::make_unique<Impl>())
{
}

LinkStatusItem::~LinkStatusItem() = default;

void LinkStatusItem::update(const ::deskflow::LinkStatusLine &status)
{
  m_impl->update(status);
}

void LinkStatusItem::setNoClients()
{
  m_impl->setNoClients();
}

} // namespace deskflow::gui
