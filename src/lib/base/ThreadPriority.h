/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <functional>

// fork: the threads on the mouse and keyboard path (the event loop, the network
// thread and, on macOS, the event tap thread) ask for the highest CPU scheduling
// priority the system gives an ordinary user program, so a busy machine (a
// compile, a big app) does not delay a mouse move or a key.
//
// macOS: Mach time-constraint (real-time) policy, the class audio threads use;
// the kernel drops a thread that overruns it back to normal scheduling.
// Linux: no privilege of its own, so it asks rtkit (the system service PipeWire
// uses) over D-Bus; that code needs GLib and lives in the platform layer, which
// installs it with setRaiser(). Threads that asked before that are remembered and
// raised then.
namespace deskflow::threadPriority {

//! Raise the calling thread; \p what names it in the log.
void raiseCurrentThread(const char *what);

//! (Linux) install the function that raises a thread given its kernel thread id.
using Raiser = std::function<void(long tid, const char *what)>;
void setRaiser(Raiser raiser);

} // namespace deskflow::threadPriority
