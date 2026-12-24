// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

// ActionCoordinator — single in-flight slot (PLAN.md §9.3, §18).
//
// desktopd is single-threaded, so the slot is owned by the event-loop thread.
// waitForRelease is a bounded spin on the clock rather than a condition
// variable: the caller keeps pumping the event loop while it waits.

#include "desktop/coordinator.hpp"

#include <ctime>
#include <thread>

namespace desktop {

namespace {

// Monotonic milliseconds (CLOCK_MONOTONIC via std::chrono).
std::int64_t nowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

}  // namespace

bool ActionCoordinator::tryBegin(ActionId id) {
    if (in_flight_) return false;
    in_flight_ = true;
    current_ = id;
    return true;
}

void ActionCoordinator::end(ActionId id) {
    // Idempotent and safe against double-end of the same action.
    if (!in_flight_ || current_ != id) return;
    in_flight_ = false;
    current_ = 0;
}

void ActionCoordinator::reset() {
    in_flight_ = false;
    current_ = 0;
}

bool ActionCoordinator::waitForRelease(ActionId id, int timeout_ms) {
    const std::int64_t start = nowMs();
    for (;;) {
        if (!in_flight_) return tryBegin(id);
        if (timeout_ms >= 0 && nowMs() - start >= timeout_ms) return false;
        std::this_thread::yield();
    }
}

}  // namespace desktop