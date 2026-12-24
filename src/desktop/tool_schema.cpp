// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

// NativeToolSet — tool definitions + strict param validation (§11, §9.1).
//
// The schemas below are the single source of truth for both server-side
// dispatch validation and any future tool advertisement. Validation is
// strict (§9.1): params must be an object, every required key must be
// present with the declared type, and unknown keys are rejected.

#include <limits>  // std::numeric_limits (GCC 14 does not pull it in transitively)

#include "desktop/tool_schema.hpp"

namespace desktop {

namespace {

Json strProp() {
    return Json::object(Json::Object{{"type", Json::string("string")}});
}

Json intProp(std::int64_t minimum, std::int64_t maximum) {
    return Json::object(Json::Object{
        {"type", Json::string("integer")},
        {"minimum", Json::integer(minimum)},
        {"maximum", Json::integer(maximum)},
    });
}

Json boolProp() {
    return Json::object(Json::Object{{"type", Json::string("boolean")}});
}

Json strArrayProp() {
    return Json::object(Json::Object{
        {"type", Json::string("array")},
        {"items", Json::string("string")},
    });
}

Json objSchema(Json::Object properties, Json::Array required) {
    return Json::object(Json::Object{
        {"type", Json::string("object")},
        {"properties", Json::object(std::move(properties))},
        {"required", Json::array(std::move(required))},
        {"additionalProperties", Json::boolean(false)},
    });
}

// Targeting pair shared by window-addressed tools: window_id (integer) or
// title (string). At least one must be present; the either-or is enforced by
// the dispatch layer (a JSON-Schema oneOf would not survive our minimal
// validator, and the error message is better here).
Json::Object targetProps() {
    return Json::Object{
        {"window_id", intProp(1, 0x7FFFFFFF)},
        {"title", strProp()},
    };
}

}  // namespace

const std::vector<ToolDefinition>& nativeToolDefinitions() {
    static const std::vector<ToolDefinition> defs = {
        {"desktop_status",
         "Read-only daemon/desktop status: revision, window count, focused "
         "window, capture backend, catalog summary. No params.",
         objSchema(Json::Object{}, Json::Array{})},
        {"desktop_snapshot",
         "Observe: refresh the window tree from i3 and return a full snapshot "
         "(revision, capture_id, windows, focus) with the screenshot attached "
         "as the frame's binary payload. No params.",
         objSchema(Json::Object{}, Json::Array{})},
        {"desktop_launch",
         "Launch an application by catalog id (only enabled entries). The "
         "daemon spawns the fixed argv; no shell, no paths from the caller.",
         objSchema(Json::Object{{"app_id", strProp()}},
                   Json::Array{Json::string("app_id")})},
        {"desktop_focus",
         "Focus a window. Provide window_id (from a snapshot) or title "
         "(unique-substring). Exactly one.",
         objSchema(targetProps(), Json::Array{})},
        {"desktop_click",
         "Click inside a window at window-relative offsets (dx, dy). Must be "
         "grounded on the latest observation: capture_id and revision are "
         "required and checked for freshness.",
         objSchema(
             Json::Object{
                 {"window_id", intProp(1, 0x7FFFFFFF)},
                 {"title", strProp()},
                 {"dx", intProp(-100000, 100000)},
                 {"dy", intProp(-100000, 100000)},
                 {"right", boolProp()},
                 {"double_click", boolProp()},
                 {"capture_id", intProp(1, std::numeric_limits<std::int64_t>::max())},
                 {"revision", intProp(0, std::numeric_limits<std::int64_t>::max())},
             },
             Json::Array{Json::string("dx"), Json::string("dy"),
                         Json::string("capture_id"), Json::string("revision")})},
        {"desktop_type",
         "Type UTF-8 text into the focused window via clipboard paste. "
         "secret=true marks the payload for approval/redaction (the text is "
         "never logged).",
         objSchema(Json::Object{{"text", strProp()}, {"secret", boolProp()}},
                   Json::Array{Json::string("text")})},
        {"desktop_key",
         "Send a key chord (keysym names, e.g. [\"ctrl\",\"s\"]). Press order "
         "as given; all keys released before returning.",
         objSchema(Json::Object{{"keys", strArrayProp()}},
                   Json::Array{Json::string("keys")})},
        {"desktop_scroll",
         "Scroll inside a window at window-relative offsets. clicks > 0 scrolls "
         "down, < 0 up. Grounding required (capture_id + revision).",
         objSchema(
             Json::Object{
                 {"window_id", intProp(1, 0x7FFFFFFF)},
                 {"title", strProp()},
                 {"dx", intProp(-100000, 100000)},
                 {"dy", intProp(-100000, 100000)},
                 {"clicks", intProp(-100, 100)},
                 {"capture_id", intProp(1, std::numeric_limits<std::int64_t>::max())},
                 {"revision", intProp(0, std::numeric_limits<std::int64_t>::max())},
             },
             Json::Array{Json::string("clicks"), Json::string("capture_id"),
                         Json::string("revision")})},
        {"desktop_wait",
         "Bounded wait for a window condition: gone=false waits until a window "
         "with the given title exists, gone=true until it disappears. "
         "timeout_ms capped at 30000.",
         objSchema(Json::Object{
                       {"title", strProp()},
                       {"gone", boolProp()},
                       {"timeout_ms", intProp(1, 30000)},
                   },
                   Json::Array{Json::string("title")})},
        {"desktop_close",
         "Close a window politely (WM close request via i3). Windows matching "
         "protected title patterns are refused.",
         objSchema(targetProps(), Json::Array{})},
        {"desktop_clipboard_set",
         "Own CLIPBOARD/PRIMARY with the given UTF-8 text (used before pasting "
         "into apps that need pre-set clipboard content).",
         objSchema(Json::Object{{"text", strProp()}},
                   Json::Array{Json::string("text")})},
    };
    return defs;
}

DesktopResult<void> validateParams(const std::string& method,
                                   const Json& params, std::string& err) {
    const ToolDefinition* tool = nullptr;
    for (const ToolDefinition& t : nativeToolDefinitions()) {
        if (t.method == method) { tool = &t; break; }
    }
    if (tool == nullptr) {
        err = "unknown method: " + method;
        return DesktopResult<void>::makeError(ErrorCode::InvalidRequest, err);
    }
    if (!params.isObject()) {
        err = method + ": params must be a JSON object";
        return DesktopResult<void>::makeError(ErrorCode::InvalidRequest, err);
    }

    const Json& schema = tool->parameters_schema;
    const Json::Object* props = nullptr;
    if (schema.contains("properties") && schema["properties"].isObject()) {
        props = &schema["properties"].asObject();
    }

    // Required keys first (clearer error than the unknown-key walk).
    if (schema.contains("required") && schema["required"].isArray()) {
        for (const Json& r : schema["required"].asArray()) {
            if (!r.isString()) continue;
            if (!params.contains(r.asString())) {
                err = method + ": missing required parameter '" + r.asString() + "'";
                return DesktopResult<void>::makeError(ErrorCode::InvalidRequest, err);
            }
        }
    }

    for (const auto& kv : params.asObject()) {
        const std::string& key = kv.first;
        const Json& val = kv.second;
        if (props == nullptr || props->find(key) == props->end()) {
            err = method + ": unknown parameter '" + key + "'";
            return DesktopResult<void>::makeError(ErrorCode::InvalidRequest, err);
        }
        const Json& ps = props->at(key);
        const std::string type =
            ps.contains("type") && ps["type"].isString() ? ps["type"].asString() : "";
        if (type == "string") {
            if (!val.isString()) {
                err = method + ": parameter '" + key + "' must be a string";
                return DesktopResult<void>::makeError(ErrorCode::InvalidRequest, err);
            }
        } else if (type == "integer") {
            if (!val.isNumber() || !val.isInteger()) {
                err = method + ": parameter '" + key + "' must be an integer";
                return DesktopResult<void>::makeError(ErrorCode::InvalidRequest, err);
            }
            if (ps.contains("minimum") && val.asNumber() < ps["minimum"].asNumber()) {
                err = method + ": parameter '" + key + "' below minimum";
                return DesktopResult<void>::makeError(ErrorCode::InvalidRequest, err);
            }
            if (ps.contains("maximum") && val.asNumber() > ps["maximum"].asNumber()) {
                err = method + ": parameter '" + key + "' above maximum";
                return DesktopResult<void>::makeError(ErrorCode::InvalidRequest, err);
            }
        } else if (type == "boolean") {
            if (!val.isBool()) {
                err = method + ": parameter '" + key + "' must be a boolean";
                return DesktopResult<void>::makeError(ErrorCode::InvalidRequest, err);
            }
        } else if (type == "array") {
            if (!val.isArray()) {
                err = method + ": parameter '" + key + "' must be an array";
                return DesktopResult<void>::makeError(ErrorCode::InvalidRequest, err);
            }
            if (ps.contains("items") && ps["items"].isString() &&
                ps["items"].asString() == "string") {
                for (const Json& item : val.asArray()) {
                    if (!item.isString()) {
                        err = method + ": parameter '" + key +
                              "' must contain only strings";
                        return DesktopResult<void>::makeError(ErrorCode::InvalidRequest, err);
                    }
                }
            }
        } else {
            // Schema authoring bug; fail closed.
            err = method + ": internal schema error for parameter '" + key + "'";
            return DesktopResult<void>::makeError(ErrorCode::InvalidRequest, err);
        }
    }

    return DesktopResult<void>::makeOk();
}

}  // namespace desktop