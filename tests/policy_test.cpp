// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

// DesktopPolicy decision-matrix tests (PLAN.md §17.5–17.10). Pure CPU.

#include <string>

#include "desktop/action.hpp"
#include "desktop/app_catalog.hpp"
#include "desktop/config.hpp"
#include "desktop/policy.hpp"
#include "test_common.hpp"

using namespace desktop;

namespace {

const char* kCatalogYaml =
    "applications:\n"
    "  terminal:\n"
    "    executable: /usr/bin/xterm\n"
    "    enabled: true\n"
    "  browser:\n"
    "    executable: /usr/bin/firefox\n"
    "    enabled: false\n";

DesktopConfig makeConfig(ApprovalMode mode, const std::string& protected_patterns) {
    DesktopConfig c;
    c.security.approval_mode = mode;
    c.security.protected_window_patterns = protected_patterns;
    return c;
}

DesktopAction launchAction(const std::string& app_id) {
    DesktopAction a;
    a.kind = ActionKind::Launch;
    a.app_id = app_id;
    return a;
}

DesktopAction typeAction(const std::string& text, bool secret) {
    DesktopAction a;
    a.kind = ActionKind::Type;
    a.text = text;
    a.secret = secret;
    return a;
}

DesktopAction coordAction(ActionKind k) {
    DesktopAction a;
    a.kind = k;
    a.window_id = 42;
    if (k == ActionKind::Scroll) a.scroll_clicks = 3;
    return a;
}

DesktopAction closeAction(const std::string& title) {
    DesktopAction a;
    a.kind = ActionKind::Close;
    a.title_hint = title;
    return a;
}

bool verdictIs(const DesktopPolicy::Decision& d, DesktopPolicy::Verdict v) {
    return d.verdict == v;
}

void testApprovalsEnabledAndSecretAllowed() {
    AppCatalog catalog;
    std::string err;
    auto cr = AppCatalog::loadFromString(kCatalogYaml, err);
    CHECK(cr.isOk());
    if (!cr.isOk()) return;

    DesktopConfig strict = makeConfig(ApprovalMode::approve_secret, "");
    DesktopConfig loose = makeConfig(ApprovalMode::auto_all, "");

    DesktopPolicy p_strict(strict, cr.value());
    DesktopPolicy p_loose(loose, cr.value());

    CHECK(p_strict.approvalsEnabled());
    CHECK(!p_loose.approvalsEnabled());

    // secretAllowed: non-secret always passes; secret passes only on auto_all.
    CHECK(p_strict.secretAllowed(false));
    CHECK(!p_strict.secretAllowed(true));
    CHECK(p_loose.secretAllowed(true));
}

void testCatalogChecks() {
    std::string err;
    auto cr = AppCatalog::loadFromString(kCatalogYaml, err);
    CHECK(cr.isOk());
    if (!cr.isOk()) return;
    DesktopConfig cfg = makeConfig(ApprovalMode::approve_secret, "");
    DesktopPolicy policy(cfg, cr.value());

    // Known + enabled -> Allow.
    auto d = policy.evaluate(launchAction("terminal"), true);
    CHECK(verdictIs(d, DesktopPolicy::Verdict::Allow));
    CHECK(!d.reason.empty());

    // Known + disabled -> Deny.
    d = policy.evaluate(launchAction("browser"), true);
    CHECK(verdictIs(d, DesktopPolicy::Verdict::Deny));
    CHECK(d.reason.find("disabled") != std::string::npos);

    // Unknown id -> Deny, reason names the id.
    d = policy.evaluate(launchAction("photoshop"), true);
    CHECK(verdictIs(d, DesktopPolicy::Verdict::Deny));
    CHECK(d.reason.find("photoshop") != std::string::npos);

    // Empty catalog denies everything.
    AppCatalog empty;
    DesktopPolicy p_empty(cfg, empty);
    d = p_empty.evaluate(launchAction("terminal"), true);
    CHECK(verdictIs(d, DesktopPolicy::Verdict::Deny));
}

void testSecretApproval() {
    std::string err;
    auto cr = AppCatalog::loadFromString(kCatalogYaml, err);
    CHECK(cr.isOk());
    if (!cr.isOk()) return;

    // approve_secret: secret Type -> NeedApproval.
    DesktopConfig strict = makeConfig(ApprovalMode::approve_secret, "");
    DesktopPolicy p_strict(strict, cr.value());
    auto d = p_strict.evaluate(typeAction("hunter2", true), true);
    CHECK(verdictIs(d, DesktopPolicy::Verdict::NeedApproval));
    CHECK(!d.reason.empty());
    // Reason must never contain the secret text.
    CHECK(d.reason.find("hunter2") == std::string::npos);

    // Non-secret Type under approve_secret -> Allow.
    d = p_strict.evaluate(typeAction("hello", false), true);
    CHECK(verdictIs(d, DesktopPolicy::Verdict::Allow));

    // auto_all: secret Type -> Allow (no approval gate).
    DesktopConfig loose = makeConfig(ApprovalMode::auto_all, "");
    DesktopPolicy p_loose(loose, cr.value());
    d = p_loose.evaluate(typeAction("hunter2", true), true);
    CHECK(verdictIs(d, DesktopPolicy::Verdict::Allow));
    CHECK(d.reason.find("hunter2") == std::string::npos);
}

void testGroundingChecks() {
    std::string err;
    auto cr = AppCatalog::loadFromString(kCatalogYaml, err);
    CHECK(cr.isOk());
    if (!cr.isOk()) return;
    DesktopConfig cfg = makeConfig(ApprovalMode::approve_secret, "");
    DesktopPolicy policy(cfg, cr.value());

    // Ungrounded coordinate actions -> Deny.
    auto d = policy.evaluate(coordAction(ActionKind::Click), false);
    CHECK(verdictIs(d, DesktopPolicy::Verdict::Deny));
    CHECK(d.reason.find("ground") != std::string::npos ||
          d.reason.find("observ") != std::string::npos);

    d = policy.evaluate(coordAction(ActionKind::Scroll), false);
    CHECK(verdictIs(d, DesktopPolicy::Verdict::Deny));

    // Grounded coordinate actions -> Allow.
    d = policy.evaluate(coordAction(ActionKind::Click), true);
    CHECK(verdictIs(d, DesktopPolicy::Verdict::Allow));
    d = policy.evaluate(coordAction(ActionKind::Scroll), true);
    CHECK(verdictIs(d, DesktopPolicy::Verdict::Allow));

    // Non-coordinate actions ignore the grounding flag.
    d = policy.evaluate(closeAction("some window"), false);
    CHECK(verdictIs(d, DesktopPolicy::Verdict::Allow));
}

void testProtectedWindowClose() {
    std::string err;
    auto cr = AppCatalog::loadFromString(kCatalogYaml, err);
    CHECK(cr.isOk());
    if (!cr.isOk()) return;

    DesktopConfig cfg = makeConfig(ApprovalMode::approve_secret,
                                   "Ariadne console, desktopd");
    DesktopPolicy policy(cfg, cr.value());

    // Exact fragment -> Deny, reason quotes the pattern.
    auto d = policy.evaluate(closeAction("Ariadne console — do not close"), true);
    CHECK(verdictIs(d, DesktopPolicy::Verdict::Deny));
    CHECK(d.reason.find("Ariadne console") != std::string::npos);

    // Second pattern, whitespace-tolerant split.
    d = policy.evaluate(closeAction("desktopd supervisor"), true);
    CHECK(verdictIs(d, DesktopPolicy::Verdict::Deny));

    // Substring match counts: the pattern must appear inside the title.
    d = policy.evaluate(closeAction("x Ariadne console y"), true);
    CHECK(verdictIs(d, DesktopPolicy::Verdict::Deny));

    // A partial pattern hit is NOT protected (pattern is a full fragment).
    d = policy.evaluate(closeAction("x Ariadne y"), true);
    CHECK(verdictIs(d, DesktopPolicy::Verdict::Allow));

    // Non-matching title -> Allow.
    d = policy.evaluate(closeAction("Untitled - xterm"), true);
    CHECK(verdictIs(d, DesktopPolicy::Verdict::Allow));

    // No patterns configured -> nothing protected.
    DesktopConfig open = makeConfig(ApprovalMode::approve_secret, "");
    DesktopPolicy p_open(open, cr.value());
    d = p_open.evaluate(closeAction("Ariadne console"), true);
    CHECK(verdictIs(d, DesktopPolicy::Verdict::Allow));

    // Close without a title hint (window_id targeting) -> Allow at policy
    // level; the core resolves the title.
    DesktopAction by_id;
    by_id.kind = ActionKind::Close;
    by_id.window_id = 7;
    d = policy.evaluate(by_id, true);
    CHECK(verdictIs(d, DesktopPolicy::Verdict::Allow));
}

void testReadOnlyAndOtherActions() {
    std::string err;
    auto cr = AppCatalog::loadFromString(kCatalogYaml, err);
    CHECK(cr.isOk());
    if (!cr.isOk()) return;
    DesktopConfig cfg = makeConfig(ApprovalMode::approve_secret, "Ariadne");
    DesktopPolicy policy(cfg, cr.value());

    // Reads and Focus are never gated by these checks.
    for (ActionKind k : {ActionKind::Wait, ActionKind::Capture,
                         ActionKind::Observe, ActionKind::Focus}) {
        DesktopAction a;
        a.kind = k;
        a.title_hint = "Ariadne";  // even a protected title
        auto d = policy.evaluate(a, false);  // grounding flag irrelevant
        if (!verdictIs(d, DesktopPolicy::Verdict::Allow)) {
            ::ddtest::reportFailure(__FILE__, __LINE__,
                                    std::string("read-only/focus action should be allowed"));
        }
    }
}

void testCheckOrdering() {
    std::string err;
    auto cr = AppCatalog::loadFromString(kCatalogYaml, err);
    CHECK(cr.isOk());
    if (!cr.isOk()) return;
    DesktopConfig cfg = makeConfig(ApprovalMode::approve_secret, "Ariadne");
    DesktopPolicy policy(cfg, cr.value());

    // Catalog beats everything: unknown app id denies even when the
    // grounding flag is false.
    auto d = policy.evaluate(launchAction("ghost"), false);
    CHECK(verdictIs(d, DesktopPolicy::Verdict::Deny));
    CHECK(d.reason.find("catalog") != std::string::npos);

    // A Type action is not subject to catalog/grounding checks.
    d = policy.evaluate(typeAction("s3cret", true), false);
    CHECK(verdictIs(d, DesktopPolicy::Verdict::NeedApproval));
}

}  // namespace

int main() {
    testApprovalsEnabledAndSecretAllowed();
    testCatalogChecks();
    testSecretApproval();
    testGroundingChecks();
    testProtectedWindowClose();
    testReadOnlyAndOtherActions();
    testCheckOrdering();
    return ddtest::finish("policy");
}