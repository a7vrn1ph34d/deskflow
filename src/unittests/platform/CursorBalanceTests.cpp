/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "CursorBalanceTests.h"

#include "platform/CursorBalance.h"

using deskflow::cursor::showAfterHides;

namespace {

// A stand-in for WindowServer's cursor state for one connection. resetOnShow:
// when macOS shows the hidden cursor (another app came to the front) it also
// drops our hide count; otherwise it only shows it until our next hide, and the
// count keeps stacking.
struct FakeCursor
{
  bool resetOnShow;
  int count = 0;
  bool shownByMacOS = false;

  void hide()
  {
    ++count;
    shownByMacOS = false;
  }
  bool show()
  {
    if (count > 0) {
      --count;
    }
    return true;
  }
  void macOSShows()
  {
    if (resetOnShow) {
      count = 0;
    }
    shownByMacOS = true;
  }
  bool visible() const
  {
    return count == 0 || shownByMacOS;
  }
};

// leave() hides once; while on the client macOS shows the cursor `activations`
// times and the server hides it again each time. Returns the hides it made.
int leaveWithActivations(FakeCursor &c, int activations)
{
  c.hide();
  int hides = 1;
  for (int i = 0; i < activations; ++i) {
    c.macOSShows();
    c.hide();
    ++hides;
  }
  return hides;
}

} // namespace

void CursorBalanceTests::plainLeaveEnter()
{
  FakeCursor c{true};
  const int hides = leaveWithActivations(c, 0);
  QVERIFY(!c.visible());
  QCOMPARE(showAfterHides(hides, [&] { return c.show(); }, [&] { return c.visible(); }), 1);
  QVERIFY(c.visible());
  QCOMPARE(c.count, 0);
}

void CursorBalanceTests::afterRehides_macOSResetsCount()
{
  for (int activations = 1; activations <= 5; ++activations) {
    FakeCursor c{true};
    const int hides = leaveWithActivations(c, activations);
    QVERIFY(!c.visible());
    const int shows = showAfterHides(hides, [&] { return c.show(); }, [&] { return c.visible(); });
    QVERIFY(c.visible());
    QCOMPARE(shows, 1); // only one hide is still counted
    QCOMPARE(c.count, 0);
  }
}

void CursorBalanceTests::afterRehides_countStacks()
{
  for (int activations = 1; activations <= 5; ++activations) {
    FakeCursor c{false};
    const int hides = leaveWithActivations(c, activations);
    QVERIFY(!c.visible());
    const int shows = showAfterHides(hides, [&] { return c.show(); }, [&] { return c.visible(); });
    QVERIFY(c.visible());
    QCOMPARE(shows, hides);
    QCOMPARE(c.count, 0);
  }
}

void CursorBalanceTests::lateVisibility_neverMoreShowsThanHides()
{
  // visible() reports the state from before the last show (a display update
  // that lands late): the loop over-shoots, but never past the hides it made.
  FakeCursor c{true};
  const int hides = leaveWithActivations(c, 3);
  bool lastVisible = c.visible();
  int shows = showAfterHides(
      hides,
      [&] {
        lastVisible = c.visible();
        return c.show();
      },
      [&] { return lastVisible; }
  );
  QVERIFY(shows <= hides);
  QVERIFY(c.visible()); // the real state is visible; the caller's later re-check sees it
}

void CursorBalanceTests::showError_stops()
{
  int calls = 0;
  QCOMPARE(showAfterHides(3, [&] { ++calls; return false; }, [] { return false; }), 0);
  QCOMPARE(calls, 1);
}

QTEST_MAIN(CursorBalanceTests)
