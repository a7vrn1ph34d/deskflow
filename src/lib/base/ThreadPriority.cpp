/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "base/ThreadPriority.h"

#include "base/Log.h"

#include <mutex>
#include <string>
#include <utility>
#include <vector>

#if defined(__APPLE__)
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/thread_policy.h>
#include <pthread.h>
#elif defined(__linux__)
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace deskflow::threadPriority {

namespace {
std::mutex s_mutex;
Raiser s_raiser;
std::vector<std::pair<long, std::string>> s_waiting;
} // namespace

#if defined(__APPLE__)

void raiseCurrentThread(const char *what)
{
  // aperiodic real-time thread: up to 2 ms of CPU within any 5 ms once it wakes,
  // preemptible. An input event needs microseconds; heavier work (a clipboard
  // image) overruns this and the kernel moves the thread back to normal
  // scheduling for a while instead of letting it starve the machine.
  mach_timebase_info_data_t tb;
  mach_timebase_info(&tb);
  const auto abs = [&tb](double ms) { return static_cast<uint32_t>(ms * 1e6 * tb.denom / tb.numer); };
  thread_time_constraint_policy_data_t policy;
  policy.period = 0;
  policy.computation = abs(2);
  policy.constraint = abs(5);
  policy.preemptible = TRUE;
  const kern_return_t rc = thread_policy_set(
      pthread_mach_thread_np(pthread_self()), THREAD_TIME_CONSTRAINT_POLICY, reinterpret_cast<thread_policy_t>(&policy),
      THREAD_TIME_CONSTRAINT_POLICY_COUNT
  );
  if (rc == KERN_SUCCESS) {
    LOG_INFO("diag: %s thread runs with real-time priority", what);
  } else {
    LOG_WARN("could not give the %s thread real-time priority (error %d)", what, rc);
  }
}

void setRaiser(Raiser)
{
  // not used on macOS
}

#else

void raiseCurrentThread(const char *what)
{
#if defined(__linux__)
  const long tid = static_cast<long>(syscall(SYS_gettid));
#else
  const long tid = 0;
#endif
  Raiser raiser;
  {
    std::scoped_lock lock(s_mutex);
    if (!s_raiser) {
      s_waiting.emplace_back(tid, what);
      return;
    }
    raiser = s_raiser;
  }
  raiser(tid, what);
}

void setRaiser(Raiser raiser)
{
  std::vector<std::pair<long, std::string>> waiting;
  {
    std::scoped_lock lock(s_mutex);
    s_raiser = raiser;
    waiting.swap(s_waiting);
  }
  for (const auto &[tid, what] : waiting) {
    raiser(tid, what.c_str());
  }
}

#endif

} // namespace deskflow::threadPriority
