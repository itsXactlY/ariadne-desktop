// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

// ToolHandler — wire request -> DesktopCore dispatch (§11).
//
// Flow per request:
//   1. core open?            no -> NotReady
//   2. validateParams()      fail -> InvalidRequest (strict, §9.1)
//   3. either-or targeting   window_id XOR title enforced here (the schema
//                            cannot express it in our minimal validator)
//   4. DesktopCore call      policy/freshness/verification inside the core
//   5. desktop_snapshot      PNG bytes ride along as the frame's binary

#include "desktop/tool_handler.hpp"

#include "desktop/tool_schema.hpp"

namespace desktop {

namespace {

bool hasInt(const Json& params, const char* key, std::int64_t& out) {
    if (!params.contains(key)) return false;
    const Json& v = params[key];
    if (!v.isNumber() || !v.isInteger()) return false;
    out = v.asInteger();
    return true;
}

std::int64_t intOr(const Json& params, const char* key, std::int64_t def) {
    std::int64_t v = 0;
    if (hasInt(params, key, v)) return v;
    return def;
}

bool boolOr(const Json& params, const char* key, bool def) {
    if (params.contains(key) && params[key].isBool()) return params[key].asBool();
    return def;
}

// Resolve window targeting: exactly one of window_id / title. Returns false
// and fills err when the pair is absent or both present.
bool resolveTarget(const Json& params, WindowId& id, std::string& title_hint,
                   std::string& err) {
    bool has_id = params.contains("window_id");
    bool has_title = params.contains("title") && params["title"].isString();
    if (has_id == has_title) {
        err = "provide exactly one of window_id / title";
        return false;
    }
    id = 0;
    title_hint.clear();
    if (has_id) {
        std::int64_t raw = 0;
        if (!hasInt(params, "window_id", raw) || raw < 1 ||
            raw > 0x7FFFFFFFLL) {
            err = "window_id out of range";
            return false;
        }
        id = static_cast<WindowId>(raw);
    } else {
        title_hint = params["title"].asString();
    }
    return true;
}

}  // namespace

DesktopServer::FrameHandler makeToolHandler(DesktopCore& core) {
    return [&core](const RequestEnvelope& req, WireFrame& out_frame)
        -> DesktopResult<Json> {
        if (!core.isOpen()) {
            return DesktopResult<Json>::makeError(
                ErrorCode::NotReady, "desktop core not open");
        }

        std::string err;
        const DesktopResult<void> v = validateParams(req.method, req.params, err);
        if (!v.isOk()) {
            return DesktopResult<Json>::makeError(ErrorCode::InvalidRequest, err);
        }

        const Json& p = req.params;

        if (req.method == "desktop_status") {
            return core.status();
        }
        if (req.method == "desktop_snapshot") {
            std::vector<std::uint8_t> png;
            auto r = core.snapshot(&png);
            if (r.isOk()) out_frame.binary = std::move(png);
            return r;
        }
        if (req.method == "desktop_launch") {
            return core.launch(p["app_id"].asString());
        }
        if (req.method == "desktop_focus") {
            WindowId id = 0;
            std::string title;
            if (!resolveTarget(p, id, title, err)) {
                return DesktopResult<Json>::makeError(ErrorCode::InvalidRequest, err);
            }
            return id != 0 ? core.focus(id) : core.focusTitle(title);
        }
        if (req.method == "desktop_click") {
            WindowId id = 0;
            std::string title;
            if (!resolveTarget(p, id, title, err)) {
                return DesktopResult<Json>::makeError(ErrorCode::InvalidRequest, err);
            }
            DesktopCore::Grounding g;
            g.capture_id = static_cast<CaptureId>(intOr(p, "capture_id", 0));
            g.revision = static_cast<Revision>(intOr(p, "revision", 0));
            const int dx = static_cast<int>(intOr(p, "dx", 0));
            const int dy = static_cast<int>(intOr(p, "dy", 0));
            return core.click(id, title, dx, dy,
                              boolOr(p, "right", false),
                              boolOr(p, "double_click", false), g);
        }
        if (req.method == "desktop_type") {
            return core.type(p["text"].asString(), boolOr(p, "secret", false));
        }
        if (req.method == "desktop_key") {
            std::vector<std::string> keys;
            for (const Json& k : p["keys"].asArray()) keys.push_back(k.asString());
            if (keys.empty()) {
                return DesktopResult<Json>::makeError(
                    ErrorCode::InvalidRequest, "keys must not be empty");
            }
            return core.key(keys);
        }
        if (req.method == "desktop_scroll") {
            WindowId id = 0;
            std::string title;
            if (!resolveTarget(p, id, title, err)) {
                return DesktopResult<Json>::makeError(ErrorCode::InvalidRequest, err);
            }
            DesktopCore::Grounding g;
            g.capture_id = static_cast<CaptureId>(intOr(p, "capture_id", 0));
            g.revision = static_cast<Revision>(intOr(p, "revision", 0));
            return core.scroll(id, title,
                               static_cast<int>(intOr(p, "clicks", 0)), g);
        }
        if (req.method == "desktop_wait") {
            const int timeout = static_cast<int>(intOr(p, "timeout_ms", 5000));
            return core.wait(p["title"].asString(), boolOr(p, "gone", false),
                             timeout);
        }
        if (req.method == "desktop_close") {
            WindowId id = 0;
            std::string title;
            if (!resolveTarget(p, id, title, err)) {
                return DesktopResult<Json>::makeError(ErrorCode::InvalidRequest, err);
            }
            return core.closeWindow(id, title);
        }
        if (req.method == "desktop_clipboard_set") {
            return core.clipboardSet(p["text"].asString());
        }

        // Unreachable: validateParams rejected unknown methods already.
        return DesktopResult<Json>::makeError(
            ErrorCode::InvalidRequest, "unhandled method: " + req.method);
    };
}

}  // namespace desktop