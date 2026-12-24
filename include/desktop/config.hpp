// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

#pragma once
// DesktopConfig — one config object, strict load (PLAN.md §4.3, §13, §17).
//
// Loaded from the manifest at the fixed path (default
// /etc/ariadne-desktop/config.json, container) — unknown top-level keys are
// rejected. Missing file = defaults (safe: approvals on, no autostart).
// Secrets (if any are ever added) live only in this file with mode 0600 and
// are never echoed by any method.

#include <string>

#include "desktop/errors.hpp"
#include "desktop/json.hpp"

namespace desktop {

enum class ApprovalMode { auto_all, approve_secret };

struct DisplayConfig {
    std::string x_display = ":0";
    std::string xauthority_path = "/run/ariadne/desktop.Xauthority";
};

struct SessionConfig {
    int max_restarts = 5;          // supervisor restart bound (§4.2)
    int restart_window_ms = 60000; // window for the restart budget
    int health_interval_ms = 30000;
};

struct SecurityConfig {
    ApprovalMode approval_mode = ApprovalMode::approve_secret;
    bool vnc_password_enabled = false;  // §17.10: warn when false
    std::string protected_window_patterns;  // comma-separated title fragments
};

struct CaptureConfig {
    int max_png_bytes = 8 << 20;
    bool prefer_shm = true;
};

struct PathsConfig {
    std::string app_catalog = "/etc/ariadne-desktop/applications.yaml";
    std::string desktopd_pid_file = "/run/ariadne/desktopd.pid";
};

struct DesktopConfig {
    DisplayConfig display;
    SessionConfig session;
    SecurityConfig security;
    CaptureConfig capture;
    PathsConfig paths;

    // Strict parse: unknown keys rejected; returns InvalidRequest on error.
    static DesktopResult<DesktopConfig> loadFile(const std::string& path,
                                                 std::string& err);
    static DesktopResult<DesktopConfig> loadFromString(const std::string& json,
                                                       std::string& err);
    Json toJson() const;
    std::string describe() const;  // safe summary (no secrets) for desktop_status
};

}  // namespace desktop
