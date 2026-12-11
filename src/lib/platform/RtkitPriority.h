/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

namespace deskflow {

//! fork: install the rtkit thread raiser (see base/ThreadPriority.h). Linux only.
void installRtkitThreadPriority();

} // namespace deskflow
