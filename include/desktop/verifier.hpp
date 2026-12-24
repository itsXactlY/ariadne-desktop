// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

#pragma once
// ActionVerifier — evidence-based postcondition checks (PLAN.md §10).
//
// Rules:
//  - verify() compares before/after DesktopState snapshots (and capture
//    validity) per action kind; the result carries the evidence string.
//  - checkGrounding() rejects coordinate actions whose capture_id/revision
//    no longer match the current state when freshness is required (§10:
//    "Require a fresh observation when the capture is too old").
//  - A generic click with no semantic postcondition is Dispatched, never
//    Verified — success is established by evidence, not assumed.

#include <string>
#include <functional>

#include "desktop/action.hpp"
#include "desktop/errors.hpp"
#include "desktop/state.hpp"
#include "desktop/types.hpp"

namespace desktop {

class ActionVerifier {
public:
    struct Evidence {
        ActionState state = ActionState::Unknown;
        std::string detail;
    };

    // Verify a mutating action against fresh state. `capture_valid`: the
    // post-action screenshot decoded as a well-formed PNG of the expected
    // dimensions (for Launch/Capture).
    Evidence verify(const DesktopAction& action, const DesktopState& before,
                    const DesktopState& after, bool capture_valid) const;

    // Freshness gate for coordinate actions. latest_capture = the most recent
    // CaptureId issued by the core. Returns StaleSession when the action's
    // grounding no longer matches.
    DesktopResult<void> checkGrounding(const DesktopAction& action,
                                       const DesktopState& current,
                                       CaptureId latest_capture,
                                       std::string& err) const;

    // Bounded wait for a window condition (used by desktop_wait and by
    // Launch verification). Polls `state` via re-ingest callbacks supplied by
    // the caller; returns true when satisfied.
    static bool waitForCondition(
        const std::string& title, bool gone, int timeout_ms,
        const std::function<bool()>& refresh,
        const std::function<const WindowInfo*(const std::string&)>& lookup);

private:
    static bool windowAppeared(const DesktopState& before,
                               const DesktopState& after,
                               const DesktopAction& action,
                               std::string& detail);
    static bool windowGone(const DesktopState& before,
                           const DesktopState& after,
                           const DesktopAction& action,
                           std::string& detail);
    static bool focusChanged(const DesktopState& before,
                             const DesktopState& after,
                             const DesktopAction& action,
                             std::string& detail);
};

}  // namespace desktop
