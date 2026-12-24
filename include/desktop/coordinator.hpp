// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

#pragma once
// ActionCoordinator — single-slot serialization of mutating actions
// (PLAN.md §9.2).
//
// "Do not introduce a mutex to solve this": the daemon is one event loop with
// one slot. A second mutating action either waits (bounded, via
// waitForRelease) or gets Busy. Read-only actions bypass the coordinator.

#include "desktop/types.hpp"

namespace desktop {

class ActionCoordinator {
public:
    // Claim the slot. Returns false when another action is in flight
    // (caller returns Busy).
    bool tryBegin(ActionId id);
    // Release the slot (must be the owning id).
    void end(ActionId id);

    // Block until the slot frees or timeout_ms expires. Returns true when
    // acquired (slot held under `id` on success), false on timeout.
    // Single-threaded daemon: implemented as bounded spin on the event loop
    // (poll-friendly), NOT a condvar.
    bool waitForRelease(ActionId id, int timeout_ms);

    bool inFlight() const { return in_flight_; }
    ActionId current() const { return current_; }
    void reset();  // daemon restart: drop any stale ownership

private:
    bool in_flight_ = false;
    ActionId current_ = 0;
};

}  // namespace desktop
