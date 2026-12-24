// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

#pragma once
// DesktopAction / ActionResult — the action vocabulary (PLAN.md §4.2, §10).
//
// Every state-changing operation flows through one DesktopAction value and
// produces one ActionResult with an explicit ActionState. "XTEST bytes went
// out" is NEVER reported as Verified; verification is evidence-based (§10).

#include <cstdint>
#include <string>
#include <vector>

#include "desktop/errors.hpp"
#include "desktop/types.hpp"

namespace desktop {

enum class ActionKind {
    Launch,      // start an approved app
    Focus,       // focus a window
    Click,       // coordinate click relative to a window
    Type,        // UTF-8 text into the focused/target window
    Key,         // key chord
    Scroll,      // scroll a window
    Close,       // close a window (kill the owning client politely: wmctl)
    Wait,        // wait for a window/state condition (read-only)
    Capture,     // screenshot (read-only)
    Observe,     // snapshot (read-only)
};

inline bool actionKindIsMutating(ActionKind k) {
    switch (k) {
        case ActionKind::Launch: case ActionKind::Focus: case ActionKind::Click:
        case ActionKind::Type: case ActionKind::Key: case ActionKind::Scroll:
        case ActionKind::Close:
            return true;
        default:
            return false;  // Wait/Capture/Observe are reads
    }
}

// §10 verification states — REJECTED/DISPATCHED/EXECUTED/VERIFIED/FAILED/UNKNOWN.
enum class ActionState {
    Rejected,    // policy/targeting refused; nothing dispatched
    Dispatched,  // sent to X/i3; postcondition not (yet) checked
    Executed,    // postcondition observed, but not independently verified
    Verified,    // postcondition verified with evidence
    Failed,      // dispatched, postcondition contradicted
    Unknown,     // result could not be established (never reported as success)
};

inline const char* actionStateToString(ActionState s) {
    switch (s) {
        case ActionState::Rejected: return "REJECTED";
        case ActionState::Dispatched: return "DISPATCHED";
        case ActionState::Executed: return "EXECUTED";
        case ActionState::Verified: return "VERIFIED";
        case ActionState::Failed: return "FAILED";
        case ActionState::Unknown: return "UNKNOWN";
    }
    return "UNKNOWN";
}

struct DesktopAction {
    ActionId id = 0;
    ActionKind kind = ActionKind::Observe;

    // Targeting: window_id wins; title_hint is a unique-substring fallback.
    WindowId window_id = 0;
    std::string title_hint;

    // Grounding (coordinate actions, §10): the capture/revision the model
    // acted on. The core rejects stale grounding when the policy requires it.
    CaptureId capture_id = 0;
    Revision grounding_revision = 0;

    // Payload:
    std::string app_id;              // Launch
    Point offset{};                  // Click/Scroll, window-relative
    bool button_right = false;       // Click
    bool double_click = false;       // Click
    std::string text;                // Type (may be secret — never logged)
    bool secret = false;             // Type: mark for redaction + approval
    std::vector<std::string> keys;   // Key chord (keysym names)
    int scroll_clicks = 0;           // Scroll: + down / - up
    int wait_timeout_ms = 5000;      // Wait bound
    std::string wait_window_title;   // Wait: title to wait for
    bool wait_window_gone = false;   // Wait: window disappearance instead
};

struct ActionResult {
    ActionId id = 0;
    ActionState state = ActionState::Unknown;
    bool ok = false;                 // state in {Verified, Executed}
    std::string detail;              // evidence: what was checked, how
    ErrorCode error = ErrorCode::Unavailable;  // meaningful when !ok
    Revision revision_after = 0;     // state revision post-action
    CaptureId capture_after = 0;     // when the action produced a capture
};

}  // namespace desktop
