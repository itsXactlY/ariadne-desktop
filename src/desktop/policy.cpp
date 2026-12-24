// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

// DesktopPolicy — pre-dispatch gate for every action (PLAN.md §17.5–17.10).
//
// Evaluation order (first failing check wins):
//   1. Catalog:      Launch requires a known, enabled app id.
//   2. Secret:       Type with secret=true requires human approval unless
//                    ApprovalMode::auto_all.
//   3. Grounding:    coordinate actions (Click/Scroll) require an action
//                    grounded on the current observation.
//   4. Protected:    Close on a window whose title matches a protected
//                    pattern is refused.
//
// Reason text is human-readable and NEVER contains the typed text or any
// secret payload (redaction by omission).

#include "desktop/policy.hpp"

#include <sstream>
#include <string>
#include <vector>

namespace desktop {

namespace {

// Split the comma-separated protected-pattern config into trimmed, non-empty
// fragments.
std::vector<std::string> splitPatterns(const std::string& csv) {
    std::vector<std::string> out;
    std::string cur;
    std::istringstream in(csv);
    while (std::getline(in, cur, ',')) {
        std::size_t b = 0, e = cur.size();
        while (b < e && (cur[b] == ' ' || cur[b] == '\t')) ++b;
        while (e > b && (cur[e - 1] == ' ' || cur[e - 1] == '\t')) --e;
        if (e > b) out.push_back(cur.substr(b, e - b));
    }
    return out;
}

}  // namespace

bool DesktopPolicy::secretAllowed(bool action_is_secret) const {
    // A non-secret action always passes. A secret action passes without a
    // human approval token only when everything is auto-approved.
    if (!action_is_secret) return true;
    return config_.security.approval_mode == ApprovalMode::auto_all;
}

DesktopPolicy::Decision DesktopPolicy::evaluate(const DesktopAction& action,
                                                bool grounding_current) const {
    Decision d;

    switch (action.kind) {
        case ActionKind::Launch: {
            // 1. Catalog check.
            const AppEntry* entry = catalog_.find(action.app_id);
            if (entry == nullptr) {
                d.verdict = Verdict::Deny;
                std::ostringstream os;
                os << "launch denied: application '" << action.app_id
                   << "' is not in the catalog";
                d.reason = os.str();
                return d;
            }
            if (!entry->enabled) {
                d.verdict = Verdict::Deny;
                std::ostringstream os;
                os << "launch denied: application '" << action.app_id << "' is disabled";
                d.reason = os.str();
                return d;
            }
            break;  // catalog satisfied; fall through to later checks
        }
        case ActionKind::Type: {
            // 2. Secret approval check. The text itself never appears here.
            if (action.secret && !secretAllowed(true)) {
                d.verdict = Verdict::NeedApproval;
                d.reason = "approval required: the action types secret text "
                           "(content redacted)";
                return d;
            }
            break;
        }
        case ActionKind::Click:
        case ActionKind::Scroll: {
            // 3. Coordinate grounding check.
            if (!grounding_current) {
                d.verdict = Verdict::Deny;
                d.reason = "rejected: coordinate action is not grounded on the "
                           "current observation; re-observe required";
                return d;
            }
            break;
        }
        case ActionKind::Close: {
            // 4. Protected-window-pattern check.
            if (!action.title_hint.empty()) {
                for (const std::string& pat :
                     splitPatterns(config_.security.protected_window_patterns)) {
                    if (action.title_hint.find(pat) != std::string::npos) {
                        d.verdict = Verdict::Deny;
                        std::ostringstream os;
                        os << "close denied: window title matches protected "
                           "pattern '" << pat << "'";
                        d.reason = os.str();
                        return d;
                    }
                }
            }
            break;
        }
        default:
            // Focus / Wait / Capture / Observe: no policy constraint here.
            break;
    }

    d.verdict = Verdict::Allow;
    d.reason = "allowed";
    return d;
}

}  // namespace desktop