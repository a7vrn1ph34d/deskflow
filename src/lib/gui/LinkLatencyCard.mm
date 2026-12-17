/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "gui/LinkLatencyCard.h"

#include <QtCore/QDebug>
#include <QtCore/QObject>
#include <QtCore/QString>
#include <QtGui/QAction>
#include <QtWidgets/QMenu>

#import <AppKit/AppKit.h>
#import <dispatch/dispatch.h>

#include <algorithm>
#include <cmath>

namespace {

using State = deskflow::gui::LinkLatencyCard::State;
using deskflow::LinkLatencyBin;
using deskflow::LinkLatencyLevel;

// Layout after Activity Monitor's CPU Load panel and the Stats app's line charts:
// no tinted background, a small grey title, a thin line over a faint area, hairline guides.
constexpr CGFloat kViewWidth = 280;
constexpr CGFloat kViewHeight = 96;
constexpr CGFloat kPadX = 14;          // menu items' text inset
constexpr CGFloat kGutter = 22;        // right of the chart: the 30/100 guide labels
constexpr CGFloat kChartTop = 27;
constexpr CGFloat kChartBottomInset = 21; // caption row below the chart
constexpr double kScaleMinMs = 4;      // log scale: 4 ms at the bottom ...
constexpr double kScaleMaxMs = 500;    // ... 500 ms and more at the top
constexpr int kChartSeconds = deskflow::LinkLatencyHistory::kSeconds;

//! fork: a named dynamic colour: AppKit picks the light or dark variant per appearance.
NSColor *deskflowDynamicColor(NSString *name, NSColor *light, NSColor *dark)
{
  if (@available(macOS 10.15, *)) {
    return [NSColor colorWithName:name
                 dynamicProvider:^NSColor *(NSAppearance *appearance) {
                   NSString *matched = [appearance
                       bestMatchFromAppearancesWithNames:@[ NSAppearanceNameAqua, NSAppearanceNameDarkAqua ]];
                   return [matched isEqualToString:NSAppearanceNameDarkAqua] ? dark : light;
                 }];
  }
  return light;
}

//! fork: the level colours are shared by the text and by every bar of the chart.
NSColor *deskflowLevelColor(LinkLatencyLevel level)
{
  static NSColor *colors[3] = {nil, nil, nil};
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    colors[0] = [deskflowDynamicColor(
                    @"DeskflowLatencyOk",
                    [NSColor colorWithSRGBRed:0x24 / 255.0 green:0x8A / 255.0 blue:0x3D / 255.0 alpha:1],
                    [NSColor colorWithSRGBRed:0x30 / 255.0 green:0xD1 / 255.0 blue:0x58 / 255.0 alpha:1]
    ) retain];
    colors[1] = [deskflowDynamicColor(
                    @"DeskflowLatencySlow",
                    [NSColor colorWithSRGBRed:0xC9 / 255.0 green:0x34 / 255.0 blue:0x00 / 255.0 alpha:1],
                    [NSColor colorWithSRGBRed:0xFF / 255.0 green:0x9F / 255.0 blue:0x0A / 255.0 alpha:1]
    ) retain];
    colors[2] = [deskflowDynamicColor(
                    @"DeskflowLatencyStall",
                    [NSColor colorWithSRGBRed:0xD7 / 255.0 green:0x00 / 255.0 blue:0x15 / 255.0 alpha:1],
                    [NSColor colorWithSRGBRed:0xFF / 255.0 green:0x45 / 255.0 blue:0x3A / 255.0 alpha:1]
    ) retain];
  });

  const int index = static_cast<int>(level);
  return colors[index >= 0 && index < 3 ? index : 0];
}

//! Height ratio on the logarithmic scale shared by the line and the guides. Typical values
//! (5-10 ms) sit near the bottom, 30 ms at ~42 %, 100 ms at ~67 %, a 500 ms stall at the top.
CGFloat deskflowChartRatio(int64_t delayMs)
{
  const double value = std::log(std::max<double>(static_cast<double>(delayMs), kScaleMinMs) / kScaleMinMs) /
                       std::log(kScaleMaxMs / kScaleMinMs);
  return static_cast<CGFloat>(std::min(1.0, std::max(0.0, value)));
}

//! The chart's single series colour (Activity Monitor and Stats use one hue per series).
NSColor *deskflowSeriesColor()
{
  return [NSColor systemBlueColor];
}

} // namespace

//! The menu item's custom view; a C++ State is owned by LinkLatencyCard::Impl.
@interface DeskflowLinkLatencyView : NSView
{
  const State *m_state;
}
- (void)setState:(const State *)state;
@end

@implementation DeskflowLinkLatencyView

- (instancetype)initWithFrame:(NSRect)frame
{
  self = [super initWithFrame:frame];
  if (self != nil) {
    m_state = nullptr;
    self.autoresizingMask = NSViewWidthSizable;
  }
  return self;
}

- (BOOL)isFlipped
{
  return YES;
}

- (void)setState:(const State *)state
{
  m_state = state;
}

- (void)drawRect:(NSRect)dirtyRect
{
  const NSRect bounds = self.bounds;
  const State fallback;
  const State &state = m_state != nullptr ? *m_state : fallback;
  const CGFloat scale = self.window != nil ? self.window.backingScaleFactor
                                           : (NSScreen.mainScreen != nil ? NSScreen.mainScreen.backingScaleFactor : 2);
  const CGFloat hairline = 1 / scale;
  const CGFloat left = NSMinX(bounds) + kPadX;
  const CGFloat right = NSMaxX(bounds) - kPadX;
  if (right - left < 80) {
    return;
  }

  // Header row: small grey uppercase title (as Activity Monitor's "CPU LOAD"), value on the right.
  NSFont *titleFont = [NSFont systemFontOfSize:10 weight:NSFontWeightSemibold];
  NSFont *valueFont = [NSFont monospacedDigitSystemFontOfSize:13 weight:NSFontWeightSemibold];
  NSFont *unitFont = [NSFont systemFontOfSize:10];
  NSFont *smallFont = [NSFont systemFontOfSize:10];
  NSFont *guideFont = [NSFont monospacedDigitSystemFontOfSize:9 weight:NSFontWeightRegular];
  const CGFloat baseline = 6 + valueFont.ascender; // shared baseline of the header row
  // In this flipped view drawAtPoint: takes the top-left corner of the line box.
  const auto topFor = [baseline](NSFont *font) { return baseline - font.ascender; };

  NSDictionary *titleAttrs = @{
    NSFontAttributeName : titleFont,
    NSForegroundColorAttributeName : [NSColor secondaryLabelColor],
    NSKernAttributeName : @0.6
  };
  [state.title.toUpper().toNSString() drawAtPoint:NSMakePoint(left, topFor(titleFont)) withAttributes:titleAttrs];

  if (state.hasValue) {
    NSDictionary *valueAttrs = @{NSFontAttributeName : valueFont, NSForegroundColorAttributeName : [NSColor labelColor]};
    NSDictionary *unitAttrs = @{NSFontAttributeName : unitFont, NSForegroundColorAttributeName : [NSColor secondaryLabelColor]};
    NSString *unit = @" ms";
    NSString *value = QString::number(state.delayMs).toNSString();
    const CGFloat unitWidth = [unit sizeWithAttributes:unitAttrs].width;
    const CGFloat valueWidth = [value sizeWithAttributes:valueAttrs].width;
    const CGFloat valueX = right - unitWidth - valueWidth;
    [value drawAtPoint:NSMakePoint(valueX, topFor(valueFont)) withAttributes:valueAttrs];
    [unit drawAtPoint:NSMakePoint(right - unitWidth, topFor(unitFont)) withAttributes:unitAttrs];
    // Status dot: the level is a state, so it gets the status colour next to its label (the number).
    const CGFloat dot = 7;
    const CGFloat dotY = baseline - valueFont.xHeight / 2 - dot / 2;
    [deskflowLevelColor(state.level) setFill];
    [[NSBezierPath bezierPathWithOvalInRect:NSMakeRect(valueX - 5 - dot, dotY, dot, dot)] fill];
  } else {
    NSDictionary *dashAttrs = @{NSFontAttributeName : valueFont, NSForegroundColorAttributeName : [NSColor tertiaryLabelColor]};
    NSString *dash = @"—";
    [dash drawAtPoint:NSMakePoint(right - [dash sizeWithAttributes:dashAttrs].width, topFor(valueFont))
        withAttributes:dashAttrs];
  }

  // Chart area.
  const CGFloat chartX = left;
  const CGFloat chartRight = right - kGutter;
  const CGFloat chartTop = NSMinY(bounds) + kChartTop;
  const CGFloat chartBottom = NSMaxY(bounds) - kChartBottomInset;
  const CGFloat chartWidth = chartRight - chartX;
  const CGFloat chartHeight = chartBottom - chartTop;
  const auto yFor = [&](int64_t delayMs) { return chartBottom - chartHeight * deskflowChartRatio(delayMs); };

  // Baseline and two guides, hairline thin and faint (Stats draws its grid at 6 % opacity);
  // without a client the chart area only holds a centred note.
  NSColor *guideColor = [[NSColor labelColor] colorWithAlphaComponent:0.10];
  NSDictionary *guideAttrs = @{NSFontAttributeName : guideFont, NSForegroundColorAttributeName : [NSColor tertiaryLabelColor]};
  for (const int64_t reference : {int64_t(30), int64_t(100)}) {
    if (!state.emptyText.isEmpty()) {
      break;
    }
    const CGFloat y = std::round(yFor(reference) * scale) / scale + hairline / 2;
    [guideColor setFill];
    NSRectFill(NSMakeRect(chartX, y - hairline / 2, chartWidth, hairline));
    NSString *label = QString::number(reference).toNSString();
    const NSSize size = [label sizeWithAttributes:guideAttrs];
    [label drawAtPoint:NSMakePoint(right - size.width, y - size.height / 2) withAttributes:guideAttrs];
  }
  [[NSColor separatorColor] setFill];
  NSRectFill(NSMakeRect(chartX, chartBottom - hairline, chartWidth, hairline));

  NSMutableParagraphStyle *truncating = [[NSMutableParagraphStyle alloc] init];
  truncating.lineBreakMode = NSLineBreakByTruncatingTail;
  NSDictionary *captionAttrs = @{
    NSFontAttributeName : smallFont,
    NSForegroundColorAttributeName : [NSColor secondaryLabelColor],
    NSParagraphStyleAttributeName : truncating
  };
  const CGFloat captionTop = chartBottom + 4;

  if (!state.emptyText.isEmpty()) {
    NSDictionary *centred = @{NSFontAttributeName : smallFont, NSForegroundColorAttributeName : [NSColor tertiaryLabelColor]};
    NSString *text = state.emptyText.toNSString();
    const NSSize size = [text sizeWithAttributes:centred];
    [text drawAtPoint:NSMakePoint(chartX + (chartWidth - size.width) / 2, chartTop + (chartHeight - size.height) / 2)
        withAttributes:centred];
    [truncating release];
    return;
  }

  const int count = static_cast<int>(std::min<size_t>(state.bins.size(), kChartSeconds));
  if (count >= 2) {
    // Points spread edge to edge: oldest second at the left, the current second at the right.
    const CGFloat step = chartWidth / (kChartSeconds - 1);
    const int offset = kChartSeconds - count;
    const auto xFor = [&](int i) { return chartX + step * (offset + i); };

    // Disconnected seconds: a full-height grey band and no line; the caption names it.
    // Consecutive seconds merge into one band (no seams between the per-second rectangles).
    [[[NSColor labelColor] colorWithAlphaComponent:0.12] setFill];
    for (int i = 0; i < count;) {
      if (!state.bins[static_cast<size_t>(i)].disconnected) {
        ++i;
        continue;
      }
      const int first = i;
      while (i < count && state.bins[static_cast<size_t>(i)].disconnected) {
        ++i;
      }
      const CGFloat half = std::max<CGFloat>(step / 2, 1.5);
      const CGFloat x0 = std::max(chartX, xFor(first) - half);
      const CGFloat x1 = std::min(chartRight, xFor(i - 1) + half);
      NSRectFill(NSMakeRect(x0, chartTop, x1 - x0, chartHeight));
    }

    // Stalls (> 100 ms): a faint red band behind the line, like PingPlotter and Ping Graph mark loss.
    [[[NSColor systemRedColor] colorWithAlphaComponent:0.22] setFill];
    for (int i = 0; i < count; ++i) {
      const LinkLatencyBin &bin = state.bins[static_cast<size_t>(i)];
      if (bin.delayMs >= 0 && bin.level == LinkLatencyLevel::Stall) {
        const CGFloat half = std::max<CGFloat>(step / 2, 1.5); // a 1 s stall stays at least 3 pt wide
        const CGFloat x0 = std::max(chartX, xFor(i) - half);
        const CGFloat x1 = std::min(chartRight, xFor(i) + half);
        NSRectFill(NSMakeRect(x0, chartTop, x1 - x0, chartHeight));
      }
    }

    // One path per run of seconds with data; only a disconnection (or the start) breaks the line.
    NSColor *series = deskflowSeriesColor();
    NSGradient *fill = [[NSGradient alloc] initWithStartingColor:[series colorWithAlphaComponent:0.40]
                                                     endingColor:[series colorWithAlphaComponent:0.10]];
    int i = 0;
    while (i < count) {
      while (i < count && state.bins[static_cast<size_t>(i)].delayMs < 0) {
        ++i;
      }
      const int first = i;
      while (i < count && state.bins[static_cast<size_t>(i)].delayMs >= 0) {
        ++i;
      }
      const int last = i - 1;
      if (last < first) {
        break;
      }
      NSBezierPath *line = [NSBezierPath bezierPath];
      for (int k = first; k <= last; ++k) {
        const NSPoint point = NSMakePoint(xFor(k), yFor(state.bins[static_cast<size_t>(k)].delayMs));
        k == first ? [line moveToPoint:point] : [line lineToPoint:point];
      }
      if (first == last) { // a lone second: a short flat segment so it stays visible
        [line lineToPoint:NSMakePoint(xFor(first) + std::max<CGFloat>(step, 1), yFor(state.bins[static_cast<size_t>(first)].delayMs))];
      }
      NSBezierPath *area = [[line copy] autorelease];
      [area lineToPoint:NSMakePoint(area.currentPoint.x, chartBottom)];
      [area lineToPoint:NSMakePoint(xFor(first), chartBottom)];
      [area closePath];
      // The gradient spans the whole chart height, so low and high stretches share one ramp.
      [NSGraphicsContext saveGraphicsState];
      [area addClip];
      [fill drawInRect:NSMakeRect(chartX, chartTop, chartWidth, chartHeight) angle:90];
      [NSGraphicsContext restoreGraphicsState];

      line.lineWidth = 1.0;
      line.lineJoinStyle = NSLineJoinStyleRound;
      line.lineCapStyle = NSLineCapStyleRound;
      [series setStroke];
      [line stroke];
    }
    [fill release];
  }

  // Caption row: last stall on the left, the time span on the right (under the chart's right end).
  NSDictionary *spanAttrs = @{NSFontAttributeName : smallFont, NSForegroundColorAttributeName : [NSColor tertiaryLabelColor]};
  NSString *span = state.spanText.toNSString();
  const CGFloat spanWidth = [span sizeWithAttributes:spanAttrs].width;
  [span drawAtPoint:NSMakePoint(chartRight - spanWidth, captionTop) withAttributes:spanAttrs];
  [state.secondLine.toNSString() drawInRect:NSMakeRect(chartX, captionTop, chartWidth - spanWidth - 8, 14)
                             withAttributes:captionAttrs];
  [truncating release];
}

@end

namespace deskflow::gui {

//! Owns the view, the C++ state behind it, and the native item it is attached to.
class LinkLatencyCard::Impl
{
public:
  Impl(QMenu *menu, QAction *placeholder) : m_menu(menu), m_placeholder(placeholder)
  {
    m_view = [[DeskflowLinkLatencyView alloc] initWithFrame:NSMakeRect(0, 0, kViewWidth, kViewHeight)];
    m_connection = QObject::connect(m_menu, &QMenu::aboutToShow, m_menu, [this] { attach(); });
    attach();
  }

  ~Impl()
  {
    QObject::disconnect(m_connection);
    if (m_menu != nullptr) {
      if (NSMenu *menu = m_menu->toNSMenu(); menu != nil) {
        for (NSMenuItem *item in menu.itemArray) {
          if (item.view == m_view) {
            item.view = nil;
          }
        }
      }
    }
    [m_view release]; // alloc above; NSMenuItem's retain is dropped when its view is cleared
    m_view = nil;
  }

  void update(const State &state)
  {
    m_state = state;
    [m_view setState:&m_state];
    m_view.toolTip = state.toolTip.toNSString();
    attach(); // Qt can recreate the NSMenuItem whenever an action changes
    [m_view setNeedsDisplay:YES];
  }

private:
  //! Idempotent: set the view only when the item does not already have it.
  void attach()
  {
    NSMenu *menu = m_menu != nullptr ? m_menu->toNSMenu() : nil;
    if (menu == nil) {
      warnOnce();
      return;
    }
    NSString *wanted = m_placeholder->text().toNSString();
    NSMenuItem *target = nil;
    for (NSMenuItem *item in menu.itemArray) {
      if ([item.title isEqualToString:wanted]) {
        target = item;
        break;
      }
    }
    if (target == nil) {
      warnOnce();
      return;
    }
    if (target.view == m_view) {
      return;
    }
    target.view = m_view; // NSMenuItem retains its view
  }

  void warnOnce()
  {
    if (!m_warned) {
      qDebug() << "LinkLatencyCard: native menu item not available yet";
      m_warned = true;
    }
  }

  QMenu *m_menu = nullptr;
  QAction *m_placeholder = nullptr;
  DeskflowLinkLatencyView *m_view = nil;
  QMetaObject::Connection m_connection;
  State m_state;
  bool m_warned = false;
};

LinkLatencyCard::LinkLatencyCard(QMenu *menu, QAction *placeholder)
    : m_impl(std::make_unique<Impl>(menu, placeholder))
{
}

LinkLatencyCard::~LinkLatencyCard() = default;

void LinkLatencyCard::update(const State &state)
{
  m_impl->update(state);
}

} // namespace deskflow::gui
