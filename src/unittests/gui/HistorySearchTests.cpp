/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

// The cases of Maccy's SearchTests.swift (commit 4f63376): the same titles,
// the same results in the same order, the same scores and ranges.

#include "gui/clipboard/HistoryModel.h"
#include "gui/clipboard/HistorySearch.h"
#include "gui/clipboard/HotkeyText.h"

#include <QTest>

using deskflow::gui::clipboard::HistoryEntry;
using deskflow::gui::clipboard::HistorySearch;
using deskflow::gui::clipboard::placeholderTitle;
using Mode = HistorySearch::Mode;

class HistorySearchTests : public QObject
{
  Q_OBJECT
private Q_SLOTS:
  void emptyQueryKeepsEverything();
  void exact();
  void fuzzy();
  void regexp();
  void mixed();
  void placeholderTitles();
  void hotkeyTexts();

private:
  const QStringList m_titles = {
      QStringLiteral("foo bar baz"), QStringLiteral("foo bar zaz"), QStringLiteral("xxx yyy zzz")
  };
  QList<int> indexes(const QString &query, Mode mode) const
  {
    QList<int> out;
    for (const auto &r : HistorySearch::search(m_titles, query, mode))
      out.append(r.index);
    return out;
  }
};

void HistorySearchTests::emptyQueryKeepsEverything()
{
  for (auto mode : {Mode::Exact, Mode::Fuzzy, Mode::Regexp, Mode::Mixed})
    QCOMPARE(indexes(QString(), mode), QList<int>({0, 1, 2}));
}

void HistorySearchTests::exact()
{
  const auto z = HistorySearch::search(m_titles, QStringLiteral("z"), Mode::Exact);
  QCOMPARE(z.size(), 3);
  QCOMPARE(z[0].ranges, HistorySearch::Ranges({{10, 10}}));
  QCOMPARE(z[1].ranges, HistorySearch::Ranges({{8, 8}}));
  QCOMPARE(z[2].ranges, HistorySearch::Ranges({{8, 8}}));
  QCOMPARE(indexes(QStringLiteral("foo"), Mode::Exact), QList<int>({0, 1}));
  QCOMPARE(indexes(QStringLiteral("za"), Mode::Exact), QList<int>({1}));
  QCOMPARE(indexes(QStringLiteral("yyy"), Mode::Exact), QList<int>({2}));
  QCOMPARE(indexes(QStringLiteral("FOO"), Mode::Exact), QList<int>({0, 1}));
  QVERIFY(indexes(QStringLiteral("fbb"), Mode::Exact).isEmpty());
  QVERIFY(indexes(QStringLiteral("m"), Mode::Exact).isEmpty());
}

void HistorySearchTests::fuzzy()
{
  struct Expect
  {
    int index;
    double score;
    HistorySearch::Ranges ranges;
  };
  const auto check = [this](const QString &query, const QList<Expect> &expected) {
    const auto results = HistorySearch::search(m_titles, query, Mode::Fuzzy);
    QCOMPARE(results.size(), expected.size());
    for (int i = 0; i < results.size(); ++i) {
      QCOMPARE(results[i].index, expected[i].index);
      QVERIFY(results[i].score.has_value());
      QVERIFY2(
          std::abs(*results[i].score - expected[i].score) < 1e-9,
          qPrintable(QStringLiteral("%1: score %2, expected %3").arg(query).arg(*results[i].score).arg(expected[i].score))
      );
      QCOMPARE(results[i].ranges, expected[i].ranges);
    }
  };
  check(QStringLiteral("z"), {{1, 0.08, {{8, 8}, {10, 10}}}, {2, 0.08, {{8, 10}}}, {0, 0.1, {{10, 10}}}});
  check(QStringLiteral("foo"), {{0, 0.0, {{0, 2}}}, {1, 0.0, {{0, 2}}}});
  check(
      QStringLiteral("za"),
      {{1, 0.08, {{5, 5}, {8, 9}}}, {0, 0.54, {{5, 5}, {9, 10}}}, {2, 0.58, {{8, 10}}}}
  );
  check(QStringLiteral("yyy"), {{2, 0.04, {{4, 6}}}});
  check(QStringLiteral("fbb"), {{0, 2.0 / 3.0, {{0, 0}, {4, 4}, {8, 8}}}, {1, 2.0 / 3.0, {{0, 0}, {4, 4}}}});
  check(QStringLiteral("m"), {});
}

void HistorySearchTests::regexp()
{
  QCOMPARE(indexes(QStringLiteral("z+"), Mode::Regexp), QList<int>({0, 1, 2}));
  QCOMPARE(indexes(QStringLiteral("^foo"), Mode::Regexp), QList<int>({0, 1}));
  QVERIFY(indexes(QStringLiteral("FOO"), Mode::Regexp).isEmpty()); // case sensitive
  QVERIFY(indexes(QStringLiteral("("), Mode::Regexp).isEmpty());   // invalid
}

void HistorySearchTests::mixed()
{
  // exact first; then regexp; then fuzzy
  QCOMPARE(indexes(QStringLiteral("za"), Mode::Mixed), QList<int>({1}));
  QCOMPARE(indexes(QStringLiteral("b.z"), Mode::Mixed), QList<int>({0}));
  QCOMPARE(indexes(QStringLiteral("fbb"), Mode::Mixed), QList<int>({0, 1}));
}

void HistorySearchTests::placeholderTitles()
{
  // an entry with no title and no thumbnail (an image whose thumbnail could not be made)
  HistoryEntry image;
  image.mimes = {QStringLiteral("image/jpeg")};
  image.bytes = 25912;
  QVERIFY(placeholderTitle(image).startsWith(QStringLiteral("Image · ")));
  HistoryEntry other;
  other.mimes = {QStringLiteral("application/x-thing")};
  QVERIFY(placeholderTitle(other).startsWith(QStringLiteral("application/x-thing · ")));
  QCOMPARE(placeholderTitle(HistoryEntry{}), QStringLiteral("(empty)"));
}

void HistorySearchTests::hotkeyTexts()
{
  using deskflow::gui::clipboard::hotkeyText;
  // the core's syntax on a Mac: Alt is ⌘, Super is ⌥; Apple's order ⌃⌥⇧⌘
  QCOMPARE(hotkeyText(QStringLiteral("Shift+Alt+v"), true), QStringLiteral("⇧⌘V"));
  QCOMPARE(hotkeyText(QStringLiteral("Shift+Cmd+v"), true), QStringLiteral("⇧⌘V"));
  QCOMPARE(hotkeyText(QStringLiteral("Alt+Control+Super+Shift+c"), true), QStringLiteral("⌃⌥⇧⌘C"));
  QCOMPARE(hotkeyText(QStringLiteral("Shift+Super+v"), false), QStringLiteral("Shift+Super+V"));
  QCOMPARE(hotkeyText(QStringLiteral("ctrl+alt+F12"), false), QStringLiteral("Ctrl+Alt+F12"));
  QCOMPARE(hotkeyText(QString(), true), QString());
}

QTEST_MAIN(HistorySearchTests)
#include "HistorySearchTests.moc"
