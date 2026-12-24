// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

#pragma once
// DesktopCore — the one owner of window state and the single dispatch point
// for every mutating action (PLAN.md §4.2, §10, §9.1).
//
// Responsibilities:
//  - Own DesktopState; refresh it from i3 on events and before verification.
//  - Assign CaptureId / ActionId / Revision monotonically.
//  - Run the policy gate, the freshness gate, then dispatch to X11/i3.
//  - Verify postconditions and produce an ActionResult with evidence.
//  - Serialize mutating actions through ActionCoordinator.
//  - Emit structured log lines for every action (secrets redacted).

#include <memory>
#include <string>
#include <vector>

#include "desktop/action.hpp"
#include "desktop/app_catalog.hpp"
#include "desktop/capture.hpp"
#include "desktop/clipboard.hpp"
#include "desktop/config.hpp"
#include "desktop/coordinator.hpp"
#include "desktop/errors.hpp"
#include "desktop/input.hpp"
#include "desktop/i3_ipc.hpp"
#include "desktop/json.hpp"
#include "desktop/policy.hpp"
#include "desktop/state.hpp"
#include "desktop/types.hpp"
#include "desktop/verifier.hpp"

namespace desktop {

class DesktopCore {
public:
    explicit DesktopCore(const DesktopConfig& config);
    ~DesktopCore();
    DesktopCore(const DesktopCore&) = delete;
    DesktopCore& operator=(const DesktopCore&) = delete;

    // Open i3, X (capture + input), clipboard. Any failure -> NotReady with
    // err; caller refuses to serve.
    DesktopResult<void> open(const std::string& i3_socket);
    void close();
    bool isOpen() const { return core_open_; }

    // ── Read-only surface (bypass the coordinator) ────────────────────
    DesktopResult<Json> status();                  // desktop_status
    // desktop_snapshot (§9.1). When png_out is non-null it receives the PNG
    // bytes to ride along as the frame's binary payload.
    DesktopResult<Json> snapshot(std::vector<std::uint8_t>* png_out = nullptr);

    // ── Mutating surface (policy + freshness + coordinator) ──────────
    DesktopResult<Json> launch(const std::string& app_id);
    DesktopResult<Json> focus(WindowId id);
    DesktopResult<Json> focusTitle(const std::string& title);

    // Grounding carried by coordinate actions (§10): the capture/revision the
    // model acted on, taken from the observation it was shown.
    struct Grounding {
        CaptureId capture_id = 0;
        Revision revision = 0;
    };

    DesktopResult<Json> click(WindowId id, const std::string& title_hint,
                              int dx, int dy, bool right, bool double_click,
                              const Grounding& grounding);
    DesktopResult<Json> type(const std::string& utf8, bool secret);
    DesktopResult<Json> key(const std::vector<std::string>& keys);
    DesktopResult<Json> scroll(WindowId id, const std::string& title_hint,
                               int clicks, const Grounding& grounding);
    DesktopResult<Json> closeWindow(WindowId id, const std::string& title_hint = "");
    DesktopResult<Json> wait(const std::string& title, bool gone,
                             int timeout_ms);
    DesktopResult<Json> clipboardSet(const std::string& text);

    // ── Event pump ────────────────────────────────────────────────────
    // Drain i3 + X events, update state (revision bumps on observable
    // change). The daemon calls this on its loop and before each dispatch.
    void pumpEvents();

    // ── Accessors for tests ───────────────────────────────────────────
    const DesktopState& state() const { return state_; }
    Revision revision() const { return state_.revision(); }
    CaptureId lastCaptureId() const { return last_capture_id_; }

private:
    // Shared machinery:
    DesktopResult<Json> dispatch(const DesktopAction& action);  // full pipeline
    DesktopResult<void> executeAction(const DesktopAction& action);
    DesktopResult<void> refreshState();                          // i3 tree -> state_
    DesktopResult<CapturedFrame> captureNow();
    ActionResult verifyAction(const DesktopAction& action,
                              const DesktopState& before);
    void logAction(const DesktopAction& action,
                   const ActionResult& result);

    DesktopConfig config_;
    std::unique_ptr<AppCatalog> catalog_;
    std::unique_ptr<DesktopPolicy> policy_;

    I3IpcClient i3_;
    X11Capture capture_;
    X11Input input_;
    ClipboardService clipboard_;
    DesktopState state_;
    ActionCoordinator coordinator_;
    ActionVerifier verifier_;

    bool core_open_ = false;
    std::string i3_socket_;
    ActionId next_action_id_ = 1;
    CaptureId last_capture_id_ = 0;
    Revision last_verified_revision_ = 0;
};

}  // namespace desktop
