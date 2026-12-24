// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

// DesktopConfig — strict JSON config load (PLAN.md §4.3, §13, §17).
//
// Contract: one config object, loaded from a fixed path. Unknown keys at ANY
// level are rejected (InvalidRequest). A missing/unreadable file yields the
// safe defaults (approvals on, no autostart) — not an error. Wrong types,
// out-of-range numbers, and malformed JSON are rejected. Secrets never exist
// in this object today; if one is ever added it lives only in the 0600 file
// and is never echoed by toJson()/describe().

#include "desktop/config.hpp"

#include <fstream>
#include <sstream>

namespace desktop {

namespace {

bool rejectUnknownKeys(const Json& obj, const char* const* allowed, std::size_t n_allowed,
                       const std::string& section, std::string& err) {
    if (!obj.isObject()) {
        err = "config section '" + section + "' must be an object";
        return false;
    }
    for (const auto& [key, value] : obj.asObject()) {
        bool known = false;
        for (std::size_t i = 0; i < n_allowed; ++i) {
            if (key == allowed[i]) { known = true; break; }
        }
        if (!known) {
            err = "unknown key '" + key + "' in config section '" + section + "'";
            return false;
        }
        (void)value;
    }
    return true;
}

bool requireString(const Json& obj, const std::string& key, std::string& out,
                   const std::string& section, std::string& err) {
    if (!obj.contains(key)) return true;  // missing -> keep default
    const Json& v = obj.asObject().at(key);
    if (!v.isString()) {
        err = "config." + section + "." + key + " must be a string";
        return false;
    }
    out = v.asString();
    return true;
}

bool requireBool(const Json& obj, const std::string& key, bool& out,
                 const std::string& section, std::string& err) {
    if (!obj.contains(key)) return true;
    const Json& v = obj.asObject().at(key);
    if (!v.isBool()) {
        err = "config." + section + "." + key + " must be a bool";
        return false;
    }
    out = v.asBool();
    return true;
}

bool requireIntRange(const Json& obj, const std::string& key, long long lo, long long hi,
                     int& out, const std::string& section, std::string& err) {
    if (!obj.contains(key)) return true;
    const Json& v = obj.asObject().at(key);
    if (!v.isNumber() || !v.isInteger()) {
        err = "config." + section + "." + key + " must be an integer";
        return false;
    }
    const long long n = static_cast<long long>(v.asInteger());
    if (n < lo || n > hi) {
        err = "config." + section + "." + key + " out of range [" + std::to_string(lo) +
              ", " + std::to_string(hi) + "]";
        return false;
    }
    out = static_cast<int>(n);
    return true;
}

Json sectionToJson(const DisplayConfig& d) {
    Json::Object o;
    o["x_display"] = Json::string(d.x_display);
    o["xauthority_path"] = Json::string(d.xauthority_path);
    return Json::object(std::move(o));
}

Json sectionToJson(const SessionConfig& s) {
    Json::Object o;
    o["max_restarts"] = Json::integer(static_cast<std::int64_t>(s.max_restarts));
    o["restart_window_ms"] = Json::integer(static_cast<std::int64_t>(s.restart_window_ms));
    o["health_interval_ms"] = Json::integer(static_cast<std::int64_t>(s.health_interval_ms));
    return Json::object(std::move(o));
}

Json sectionToJson(const SecurityConfig& s) {
    Json::Object o;
    o["approval_mode"] = Json::string(
        s.approval_mode == ApprovalMode::auto_all ? "auto_all" : "approve_secret");
    o["vnc_password_enabled"] = Json::boolean(s.vnc_password_enabled);
    o["protected_window_patterns"] = Json::string(s.protected_window_patterns);
    return Json::object(std::move(o));
}

Json sectionToJson(const CaptureConfig& c) {
    Json::Object o;
    o["max_png_bytes"] = Json::integer(static_cast<std::int64_t>(c.max_png_bytes));
    o["prefer_shm"] = Json::boolean(c.prefer_shm);
    return Json::object(std::move(o));
}

Json sectionToJson(const PathsConfig& p) {
    Json::Object o;
    o["app_catalog"] = Json::string(p.app_catalog);
    o["desktopd_pid_file"] = Json::string(p.desktopd_pid_file);
    return Json::object(std::move(o));
}

}  // namespace

DesktopResult<DesktopConfig> DesktopConfig::loadFromString(const std::string& json,
                                                           std::string& err) {
    Json root;
    if (!Json::parse(json, root, err)) {
        err = "config JSON parse error: " + err;
        return DesktopResult<DesktopConfig>::makeError(ErrorCode::InvalidRequest, err);
    }
    if (!root.isObject()) {
        err = "config must be a JSON object";
        return DesktopResult<DesktopConfig>::makeError(ErrorCode::InvalidRequest, err);
    }

    static constexpr const char* kAllowed[] = {"display", "session", "security",
                                               "capture", "paths"};
    for (const auto& kv : root.asObject()) {
        const std::string& key = kv.first;
        bool known = false;
        for (const char* k : kAllowed) {
            if (key == k) { known = true; break; }
        }
        if (!known) {
            err = "unknown top-level config key '" + key + "'";
            return DesktopResult<DesktopConfig>::makeError(ErrorCode::InvalidRequest, err);
        }
    }

    DesktopConfig cfg;  // defaults; each present section overrides

    if (root.contains("display")) {
        const Json& s = root["display"];
        static constexpr const char* kD[] = {"x_display", "xauthority_path"};
        if (!rejectUnknownKeys(s, kD, 2, "display", err))
            return DesktopResult<DesktopConfig>::makeError(ErrorCode::InvalidRequest, err);
        if (!requireString(s, "x_display", cfg.display.x_display, "display", err))
            return DesktopResult<DesktopConfig>::makeError(ErrorCode::InvalidRequest, err);
        if (!requireString(s, "xauthority_path", cfg.display.xauthority_path, "display", err))
            return DesktopResult<DesktopConfig>::makeError(ErrorCode::InvalidRequest, err);
    }

    if (root.contains("session")) {
        const Json& s = root["session"];
        static constexpr const char* kS[] = {"max_restarts", "restart_window_ms",
                                             "health_interval_ms"};
        if (!rejectUnknownKeys(s, kS, 3, "session", err))
            return DesktopResult<DesktopConfig>::makeError(ErrorCode::InvalidRequest, err);
        if (!requireIntRange(s, "max_restarts", 0, 10000, cfg.session.max_restarts,
                             "session", err))
            return DesktopResult<DesktopConfig>::makeError(ErrorCode::InvalidRequest, err);
        if (!requireIntRange(s, "restart_window_ms", 1, 3600000, cfg.session.restart_window_ms,
                             "session", err))
            return DesktopResult<DesktopConfig>::makeError(ErrorCode::InvalidRequest, err);
        if (!requireIntRange(s, "health_interval_ms", 1, 3600000, cfg.session.health_interval_ms,
                             "session", err))
            return DesktopResult<DesktopConfig>::makeError(ErrorCode::InvalidRequest, err);
    }

    if (root.contains("security")) {
        const Json& s = root["security"];
        static constexpr const char* kSec[] = {"approval_mode", "vnc_password_enabled",
                                               "protected_window_patterns"};
        if (!rejectUnknownKeys(s, kSec, 3, "security", err))
            return DesktopResult<DesktopConfig>::makeError(ErrorCode::InvalidRequest, err);
        if (s.contains("approval_mode")) {
            const Json& v = s.asObject().at("approval_mode");
            if (!v.isString()) {
                err = "config.security.approval_mode must be a string";
                return DesktopResult<DesktopConfig>::makeError(ErrorCode::InvalidRequest, err);
            }
            const std::string& m = v.asString();
            if (m == "approve_secret") {
                cfg.security.approval_mode = ApprovalMode::approve_secret;
            } else if (m == "auto_all") {
                cfg.security.approval_mode = ApprovalMode::auto_all;
            } else {
                err = "config.security.approval_mode must be 'approve_secret' or 'auto_all'";
                return DesktopResult<DesktopConfig>::makeError(ErrorCode::InvalidRequest, err);
            }
        }
        if (!requireBool(s, "vnc_password_enabled", cfg.security.vnc_password_enabled,
                         "security", err))
            return DesktopResult<DesktopConfig>::makeError(ErrorCode::InvalidRequest, err);
        if (!requireString(s, "protected_window_patterns",
                           cfg.security.protected_window_patterns, "security", err))
            return DesktopResult<DesktopConfig>::makeError(ErrorCode::InvalidRequest, err);
    }

    if (root.contains("capture")) {
        const Json& s = root["capture"];
        static constexpr const char* kC[] = {"max_png_bytes", "prefer_shm"};
        if (!rejectUnknownKeys(s, kC, 2, "capture", err))
            return DesktopResult<DesktopConfig>::makeError(ErrorCode::InvalidRequest, err);
        if (!requireIntRange(s, "max_png_bytes", 1, 1LL << 30, cfg.capture.max_png_bytes,
                             "capture", err))
            return DesktopResult<DesktopConfig>::makeError(ErrorCode::InvalidRequest, err);
        if (!requireBool(s, "prefer_shm", cfg.capture.prefer_shm, "capture", err))
            return DesktopResult<DesktopConfig>::makeError(ErrorCode::InvalidRequest, err);
    }

    if (root.contains("paths")) {
        const Json& s = root["paths"];
        static constexpr const char* kP[] = {"app_catalog", "desktopd_pid_file"};
        if (!rejectUnknownKeys(s, kP, 2, "paths", err))
            return DesktopResult<DesktopConfig>::makeError(ErrorCode::InvalidRequest, err);
        if (!requireString(s, "app_catalog", cfg.paths.app_catalog, "paths", err))
            return DesktopResult<DesktopConfig>::makeError(ErrorCode::InvalidRequest, err);
        if (!requireString(s, "desktopd_pid_file", cfg.paths.desktopd_pid_file, "paths", err))
            return DesktopResult<DesktopConfig>::makeError(ErrorCode::InvalidRequest, err);
    }

    err.clear();
    return DesktopResult<DesktopConfig>::makeOk(std::move(cfg));
}

DesktopResult<DesktopConfig> DesktopConfig::loadFile(const std::string& path,
                                                     std::string& err) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        // Missing file = safe defaults, not an error (config.hpp contract).
        err.clear();
        return DesktopResult<DesktopConfig>::makeOk(DesktopConfig{});
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    if (in.bad()) {
        err = "read error on config '" + path + "'";
        return DesktopResult<DesktopConfig>::makeError(ErrorCode::InvalidRequest, err);
    }
    return loadFromString(ss.str(), err);
}

Json DesktopConfig::toJson() const {
    // Every field is non-secret by construction; if a secret field is ever
    // added it must be omitted or redacted here.
    Json::Object o;
    o["display"] = sectionToJson(display);
    o["session"] = sectionToJson(session);
    o["security"] = sectionToJson(security);
    o["capture"] = sectionToJson(capture);
    o["paths"] = sectionToJson(paths);
    return Json::object(std::move(o));
}

std::string DesktopConfig::describe() const {
    // Safe summary for desktop_status: no secrets exist in this object, and
    // nothing sensitive (e.g. pattern text) is echoed verbatim.
    std::ostringstream os;
    int protected_count = 0;
    {
        std::string acc;
        for (char c : security.protected_window_patterns) {
            if (c == ',') { ++protected_count; acc.clear(); } else acc.push_back(c);
        }
        bool only_ws = acc.empty();
        for (char c : acc) {
            if (c != ' ' && c != '\t') { only_ws = false; break; }
        }
        if (!only_ws) ++protected_count;
    }
    os << "display=" << display.x_display
       << ", approvals="
       << (security.approval_mode == ApprovalMode::auto_all ? "auto_all" : "approve_secret")
       << ", vnc_password=" << (security.vnc_password_enabled ? "enabled" : "disabled")
       << ", protected_window_patterns=" << protected_count
       << ", app_catalog=" << paths.app_catalog;
    return os.str();
}

}  // namespace desktop