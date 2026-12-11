/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <QString>

class ClipboardHistory;

namespace deskflow::clipboard {

//! fork: copies Maccy's history (its Core Data database Storage.sqlite, with
//! the -wal/-shm beside it) into the history. Works on a copy, so Maccy may be
//! running. Items marked concealed or transient are skipped; the reps are the
//! ones Deskflow reads from the pasteboard (OSXPasteboardSync). Returns how many
//! entries were imported.
int importMaccyHistory(const QString &path, ClipboardHistory &history);

} // namespace deskflow::clipboard
