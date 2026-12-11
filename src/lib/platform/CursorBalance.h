/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

// fork (2026-12-11): showing the macOS cursor again after leave() and any
// re-hides while the pointer was on a client.
//
// macOS shows a cursor hidden by a background process whenever another app
// comes to the front (research/cursor-probe run 2), and the server hides it
// again each time. Whether macOS also resets the hide count when it does that
// is not documented: run 2 needed 2 shows after 3 hides, which fits "reset"
// with a visibility that lags one call, but not cleanly any one model. So the
// count is not trusted either way:
//   - show once, as upstream always did;
//   - then show again only while the cursor is still hidden, and never more
//     times than we hid it (an extra show could leave the count below zero, and
//     the next leave() would not hide);
//   - the caller re-checks shortly afterwards and shows once more if it is
//     still hidden (covers a visibility that updates late).

namespace deskflow::cursor {

//! Calls \p show until \p visible() or \p hides calls were made (at least one).
//! \p show returns false on error (stops). Returns the number of show calls.
template <typename Show, typename Visible> int showAfterHides(int hides, Show &&show, Visible &&visible)
{
  int shows = 0;
  do {
    if (!show()) {
      break;
    }
    ++shows;
  } while (shows < hides && !visible());
  return shows;
}

} // namespace deskflow::cursor
