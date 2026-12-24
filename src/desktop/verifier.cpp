// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

// ActionVerifier — evidence-based postcondition checks (PLAN.md §10).
//
// A condition is satisfied only after a full refresh AND event pump; the
// bounded wait loops on the caller-supplied refresh (which pumps events and
// re-reads the i3 tree) until the predicate holds or the timeout expires.
// Generic clicks/types/keys are Dispatched, never Verified: success is
// established by evidence, not assumed.

#include "desktop/verifier.hpp"

#include <algorithm>
#include <ctime>
#include <thread>

namespace desktop {

namespace {

std::int64_t nowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

std::string describe(const WindowInfo& w) {
    std::string s = "id=" + std::to_string(w.id) + " title='" + w.title + "' geom=" +
                    std::to_string(w.geometry.x) + "," + std::to_string(w.geometry.y) +
                    " " + std::to_string(w.geometry.width) + "x" +
                    std::to_string(w.geometry.height) + " workspace='" + w.workspace + "'";
    return s;
}

}  // namespace

// ---------------------------------------------------------------------------
// verify(): per-action-kind postconditions against fresh before/after state.
// ---------------------------------------------------------------------------
ActionVerifier::Evidence ActionVerifier::verify(const DesktopAction& action,
                                                const DesktopState& before,
                                                const DesktopState& after,
                                                bool capture_valid) const {
    Evidence ev;
    std::string detail;

    switch (action.kind) {
        case ActionKind::Launch: {
            if (windowAppeared(before, after, action, detail)) {
                ev.state = ActionState::Verified;
                ev.detail = detail;
            } else {
                ev.state = ActionState::Failed;
                ev.detail = detail.empty()
                                ? "no new window appeared after launch"
                                : detail;
            }
            break;
        }
        case ActionKind::Capture: {
            if (capture_valid) {
                ev.state = ActionState::Verified;
                ev.detail = "screenshot decoded as well-formed PNG of expected dimensions";
            } else {
                ev.state = ActionState::Failed;
                ev.detail = "post-action screenshot was not a well-formed PNG of "
                            "expected dimensions";
            }
            break;
        }
        case ActionKind::Focus: {
            if (focusChanged(before, after, action, detail)) {
                ev.state = ActionState::Verified;
                ev.detail = detail;
            } else {
                ev.state = ActionState::Failed;
                ev.detail = detail.empty()
                                ? "target window did not gain focus in the fresh tree"
                                : detail;
            }
            break;
        }
        case ActionKind::Close: {
            if (windowGone(before, after, action, detail)) {
                ev.state = ActionState::Verified;
                ev.detail = detail;
            } else {
                ev.state = ActionState::Failed;
                ev.detail = detail.empty()
                                ? "window still present after close"
                                : detail;
            }
            break;
        }
        case ActionKind::Click:
            ev.state = ActionState::Dispatched;
            ev.detail = "pointer event injected via XTEST";
            break;
        case ActionKind::Scroll:
            ev.state = ActionState::Dispatched;
            ev.detail = "scroll event injected via XTEST";
            break;
        case ActionKind::Type:
            ev.state = ActionState::Dispatched;
            ev.detail = action.secret
                            ? "secret text injected via XTEST (content redacted)"
                            : "text injected via XTEST";
            break;
        case ActionKind::Key:
            ev.state = ActionState::Dispatched;
            ev.detail = "key events injected via XTEST";
            break;
        case ActionKind::Wait:
            // Wait is resolved by the core (bounded loop); reaching here means
            // the condition was satisfied by the caller's own wait.
            ev.state = ActionState::Executed;
            ev.detail = "condition satisfied";
            break;
        case ActionKind::Observe:
            ev.state = ActionState::Executed;
            ev.detail = "state observed";
            break;
    }
    return ev;
}

// ---------------------------------------------------------------------------
// checkGrounding(): freshness gate for coordinate actions (§10).
// ---------------------------------------------------------------------------
DesktopResult<void> ActionVerifier::checkGrounding(const DesktopAction& action,
                                                   const DesktopState& current,
                                                   CaptureId latest_capture,
                                                   std::string& error) const {
    if (action.kind != ActionKind::Click && action.kind != ActionKind::Scroll) {
        return DesktopResult<void>::makeOk();
    }
    if (action.capture_id == 0 || action.capture_id != latest_capture) {
        error = "click/scroll capture_id does not match the latest capture "
                "(latest=" + std::to_string(latest_capture) + ", given=" +
                std::to_string(action.capture_id) + "); re-observe required";
        return DesktopResult<void>::makeError(ErrorCode::StaleSession, error);
    }
    if (action.grounding_revision != current.revision()) {
        error = "click/scroll grounding_revision is stale (current=" +
                std::to_string(current.revision()) + ", given=" +
                std::to_string(action.grounding_revision) +
                "); re-observe required";
        return DesktopResult<void>::makeError(ErrorCode::StaleSession, error);
    }
    return DesktopResult<void>::makeOk();
}

// ---------------------------------------------------------------------------
// waitForCondition(): bounded poll until the window condition holds.
// ---------------------------------------------------------------------------
bool ActionVerifier::waitForCondition(
    const std::string& title, bool gone, int timeout_ms,
    const std::function<bool()>& refresh,
    const std::function<const WindowInfo*(const std::string&)>& lookup) {
    const std::int64_t deadline = nowMs() + timeout_ms;
    for (;;) {
        if (!refresh()) return false;  // refresh failed: caller reports it
        const WindowInfo* w = lookup(title);
        if (gone) {
            if (w == nullptr) return true;  // disappeared
        } else if (w != nullptr && w->visible) {
            return true;
        }
        if (nowMs() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

// ---------------------------------------------------------------------------
// Private condition helpers. Each returns true when satisfied and fills
// `detail` with the evidence; `before` must contain the pre-action state.
// ---------------------------------------------------------------------------
bool ActionVerifier::windowAppeared(const DesktopState& before,
                                    const DesktopState& after,
                                    const DesktopAction& action,
                                    std::string& detail) {
    // Launch carries the app title hint; otherwise match any new window.
    const std::string& title = action.title_hint;
    const bool existed_before =
        !title.empty() &&
        std::any_of(before.windows().begin(), before.windows().end(),
                    [&](const WindowInfo& w) { return w.title == title; });
    if (existed_before) {
        detail = "window '" + title + "' already existed before launch";
        return false;
    }
    for (const WindowInfo& w : after.windows()) {
        if (!title.empty() && w.title != title) continue;
        // New window: present after but absent before.
        const bool was_before = std::any_of(
            before.windows().begin(), before.windows().end(),
            [&](const WindowInfo& bw) { return bw.id == w.id; });
        if (!was_before && w.visible) {
            detail = "window appeared: " + describe(w);
            return true;
        }
    }
    detail = "no new visible window after launch";
    return false;
}

bool ActionVerifier::windowGone(const DesktopState& before,
                                const DesktopState& after,
                                const DesktopAction& action,
                                std::string& detail) {
    const WindowId id = action.window_id;
    const WindowInfo* bw = nullptr;
    for (const WindowInfo& w : before.windows()) {
        if (w.id == id) {
            bw = &w;
            break;
        }
    }
    if (bw == nullptr) {
        detail = "target window was not present before close";
        return false;
    }
    for (const WindowInfo& w : after.windows()) {
        if (w.id == id) {
            detail = "window still present after close: " + describe(w);
            return false;
        }
    }
    detail = "window closed: " + describe(*bw);
    return true;
}

bool ActionVerifier::focusChanged(const DesktopState& before,
                                  const DesktopState& after,
                                  const DesktopAction& action,
                                  std::string& detail) {
    const WindowId id = action.window_id;
    const WindowInfo* bw = nullptr;
    for (const WindowInfo& w : before.windows()) {
        if (w.id == id) {
            bw = &w;
            break;
        }
    }
    if (bw == nullptr) {
        detail = "target window was not present before focus";
        return false;
    }
    // Postcondition contract (§10): after the request the target must hold
    // focus in the fresh tree. i3 auto-focuses newly launched windows, so
    // "already focused" is a legitimate verified outcome, not a failure.
    const bool was_focused = bw->focused;
    for (const WindowInfo& w : after.windows()) {
        if (w.id == id) {
            if (w.focused) {
                detail = std::string(was_focused ? "already focused: "
                                                 : "focus changed: ") +
                         describe(w);
                return true;
            }
            detail = "window present but not focused after focus request: " +
                     describe(w);
            return false;
        }
    }
    detail = "target window vanished during focus";
    return false;
}

}  // namespace desktop