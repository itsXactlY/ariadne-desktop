// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

#pragma once
// DesktopPolicy — pre-dispatch gate for every action (PLAN.md §17.5–17.10).
//
// Policy is evaluated BEFORE anything reaches X/i3 and can only reject or
// downgrade to approval-required; it never executes anything itself.
//
// Checks (in order):
//  1. Catalog: Launch requires a known, enabled app id.
//  2. Type/Key: secret=true requires ApprovalMode::approve_secret (or
//     auto_approve_secret=false + explicit approval) per config.
//  3. Coordinate grounding: window-relative Click/Scroll must carry a
//     capture_id that matches the current observation (core supplies this;
//     policy flags when the action is ungrounded).
//  4. Destructive targets: Close on a window whose title matches a protected
//     pattern (e.g. the terminal host, the desktopd console) is rejected.

#include <string>
#include <vector>

#include "desktop/action.hpp"
#include "desktop/app_catalog.hpp"
#include "desktop/config.hpp"
#include "desktop/errors.hpp"

namespace desktop {

class DesktopPolicy {
public:
    explicit DesktopPolicy(const DesktopConfig& config,
                           const AppCatalog& catalog)
        : config_(config), catalog_(catalog) {}

    enum class Verdict {
        Allow,          // dispatch immediately
        NeedApproval,   // requires human approval token
        Deny,           // refuse; nothing dispatched
    };

    struct Decision {
        Verdict verdict = Verdict::Deny;
        std::string reason;  // shown to the human / logged (secrets redacted)
    };

    Decision evaluate(const DesktopAction& action,
                      bool grounding_current) const;

    // Approval gate: true only when approvals are configured on.
    bool approvalsEnabled() const { return config_.security.approval_mode != ApprovalMode::auto_all; }

    // Secret check used by evaluate() and unit tests.
    bool secretAllowed(bool action_is_secret) const;

    const DesktopConfig& config() const { return config_; }
    const AppCatalog& catalog() const { return catalog_; }

private:
    const DesktopConfig& config_;
    const AppCatalog& catalog_;
};

}  // namespace desktop
