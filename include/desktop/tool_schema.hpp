// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

#pragma once
// NativeToolSet — tool definitions derived from the protocol (§11, §9.1).
//
// The tool set is NOT a separate authority: each tool maps 1:1 to a JSON-RPC
// method, and the schemas here are the single source for both the server
// (method dispatch validation) and any future tool advertisement.
//
// MVP tool set (PLAN.md §11):
//   desktop_status, desktop_snapshot, desktop_launch, desktop_focus,
//   desktop_click, desktop_type, desktop_key, desktop_scroll,
//   desktop_wait, desktop_close, desktop_clipboard_set

#include <string>

#include "desktop/errors.hpp"
#include "desktop/json.hpp"

namespace desktop {

struct ToolDefinition {
    std::string method;          // JSON-RPC method name
    std::string description;
    Json parameters_schema;      // JSON-Schema-ish, strict
};

// The complete MVP tool set. Pure data — no side effects.
const std::vector<ToolDefinition>& nativeToolDefinitions();

// Validate a params object against a tool's schema BEFORE dispatch. Returns
// InvalidRequest with err naming the offending field on mismatch; Ok on
// pass. Unknown top-level params are rejected (strict mode, §9.1).
DesktopResult<void> validateParams(const std::string& method,
                                   const Json& params, std::string& err);

}  // namespace desktop
