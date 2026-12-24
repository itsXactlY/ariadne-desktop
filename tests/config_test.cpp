// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

// DesktopConfig strict-load tests (PLAN.md §4.3, §17). Pure CPU, no X11.

#include <fstream>
#include <string>

#include "desktop/config.hpp"
#include "desktop/json.hpp"
#include "test_common.hpp"

using namespace desktop;

namespace {

const char* kFullJson = R"({
  "display": {"x_display": ":1", "xauthority_path": "/run/ariadne/xauth"},
  "session": {"max_restarts": 3, "restart_window_ms": 30000, "health_interval_ms": 15000},
  "security": {"approval_mode": "auto_all", "vnc_password_enabled": true,
               "protected_window_patterns": "Ariadne, console"},
  "capture": {"max_png_bytes": 4194304, "prefer_shm": false},
  "paths": {"app_catalog": "/srv/apps.yaml", "desktopd_pid_file": "/run/x.pid"}
})";

void checkDefaults(const DesktopConfig& c) {
    CHECK_EQ(c.display.x_display, std::string(":0"));
    CHECK_EQ(c.display.xauthority_path, std::string("/run/ariadne/desktop.Xauthority"));
    CHECK_EQ(c.session.max_restarts, 5);
    CHECK_EQ(c.session.restart_window_ms, 60000);
    CHECK_EQ(c.session.health_interval_ms, 30000);
    CHECK(c.security.approval_mode == ApprovalMode::approve_secret);
    CHECK(!c.security.vnc_password_enabled);
    CHECK(c.security.protected_window_patterns.empty());
    CHECK_EQ(c.capture.max_png_bytes, 8 << 20);
    CHECK(c.capture.prefer_shm);
    CHECK_EQ(c.paths.app_catalog, std::string("/etc/ariadne-desktop/applications.yaml"));
    CHECK_EQ(c.paths.desktopd_pid_file, std::string("/run/ariadne/desktopd.pid"));
}

void testDefaultsAndMissingFile() {
    std::string err;
    auto r = DesktopConfig::loadFile("/nonexistent/dir/config.json", err);
    CHECK(r.isOk());
    CHECK(err.empty());
    if (r.isOk()) checkDefaults(r.value());

    // Empty object = all defaults.
    r = DesktopConfig::loadFromString("{}", err);
    CHECK(r.isOk());
    if (r.isOk()) checkDefaults(r.value());

    // Partial section keeps other defaults.
    r = DesktopConfig::loadFromString(R"({"session": {"max_restarts": 1}})", err);
    CHECK(r.isOk());
    if (r.isOk()) {
        CHECK_EQ(r.value().session.max_restarts, 1);
        CHECK_EQ(r.value().session.restart_window_ms, 60000);
        CHECK(r.value().security.approval_mode == ApprovalMode::approve_secret);
    }
}

void testStrictRejection() {
    struct Case { const char* name; std::string json; };
    const std::vector<Case> cases = {
        {"malformed json", "{not json"},
        {"trailing characters", "{} {}"},
        {"array root", "[]"},
        {"string root", "\"x\""},
        {"unknown top-level key", R"({"display": {}, "secrets": {}})"},
        {"unknown display key", R"({"display": {"nope": 1}})"},
        {"display wrong type", R"({"display": {"x_display": 5}})"},
        {"display section not object", R"({"display": 7})"},
        {"unknown session key", R"({"session": {"restarts": 1}})"},
        {"session float rejected", R"({"session": {"max_restarts": 2.5}})"},
        {"session string rejected", R"({"session": {"max_restarts": "3"}})"},
        {"session negative rejected", R"({"session": {"max_restarts": -1}})"},
        {"session interval zero rejected", R"({"session": {"health_interval_ms": 0}})"},
        {"unknown security key", R"({"security": {"rootless": true}})"},
        {"bad approval mode", R"({"security": {"approval_mode": "yolo"}})"},
        {"approval mode not string", R"({"security": {"approval_mode": 1}})"},
        {"vnc not bool", R"({"security": {"vnc_password_enabled": "yes"}})"},
        {"patterns not string", R"({"security": {"protected_window_patterns": ["a"]}})"},
        {"unknown capture key", R"({"capture": {"format": "png"}})"},
        {"max_png_bytes string", R"({"capture": {"max_png_bytes": "8388608"}})"},
        {"unknown paths key", R"({"paths": {"logs": "/var/log"}})"},
        {"pid file number", R"({"paths": {"desktopd_pid_file": 3}})"},
    };
    for (const Case& c : cases) {
        std::string err;
        auto r = DesktopConfig::loadFromString(c.json, err);
        if (!(r.isOk() == false && !err.empty() &&
              r.code() == ErrorCode::InvalidRequest)) {
            ::ddtest::reportFailure(__FILE__, __LINE__,
                                    std::string("case '") + c.name +
                                    "' should be rejected with InvalidRequest");
        }
    }
}

void testValidFullParse() {
    std::string err;
    auto r = DesktopConfig::loadFromString(kFullJson, err);
    CHECK(r.isOk());
    if (!r.isOk()) return;
    const DesktopConfig& c = r.value();
    CHECK_EQ(c.display.x_display, std::string(":1"));
    CHECK_EQ(c.session.max_restarts, 3);
    CHECK(c.security.approval_mode == ApprovalMode::auto_all);
    CHECK(c.security.vnc_password_enabled);
    CHECK_EQ(c.security.protected_window_patterns, std::string("Ariadne, console"));
    CHECK_EQ(c.capture.max_png_bytes, 4194304);
    CHECK(!c.capture.prefer_shm);
    CHECK_EQ(c.paths.app_catalog, std::string("/srv/apps.yaml"));
}

void testRoundtrip() {
    // defaults -> json -> parse -> identical
    {
        DesktopConfig base;
        Json j = base.toJson();
        std::string text = j.serialize();
        std::string err;
        auto r = DesktopConfig::loadFromString(text, err);
        CHECK(r.isOk());
        if (r.isOk()) {
            const DesktopConfig& c = r.value();
            CHECK_EQ(c.display.x_display, base.display.x_display);
            CHECK_EQ(c.display.xauthority_path, base.display.xauthority_path);
            CHECK_EQ(c.session.max_restarts, base.session.max_restarts);
            CHECK_EQ(c.session.restart_window_ms, base.session.restart_window_ms);
            CHECK_EQ(c.session.health_interval_ms, base.session.health_interval_ms);
            CHECK(c.security.approval_mode == base.security.approval_mode);
            CHECK_EQ(c.security.vnc_password_enabled, base.security.vnc_password_enabled);
            CHECK_EQ(c.security.protected_window_patterns,
                     base.security.protected_window_patterns);
            CHECK_EQ(c.capture.max_png_bytes, base.capture.max_png_bytes);
            CHECK_EQ(c.capture.prefer_shm, base.capture.prefer_shm);
            CHECK_EQ(c.paths.app_catalog, base.paths.app_catalog);
            CHECK_EQ(c.paths.desktopd_pid_file, base.paths.desktopd_pid_file);
        }
    }
    // fully-populated config -> json -> parse -> identical
    {
        std::string err;
        auto r = DesktopConfig::loadFromString(kFullJson, err);
        CHECK(r.isOk());
        if (!r.isOk()) return;
        DesktopConfig base = r.value();
        std::string text = base.toJson().serialize();
        auto r2 = DesktopConfig::loadFromString(text, err);
        CHECK(r2.isOk());
        if (r2.isOk()) {
            const DesktopConfig& c = r2.value();
            CHECK_EQ(c.display.x_display, base.display.x_display);
            CHECK_EQ(c.session.max_restarts, base.session.max_restarts);
            CHECK(c.security.approval_mode == base.security.approval_mode);
            CHECK_EQ(c.security.protected_window_patterns,
                     base.security.protected_window_patterns);
            CHECK_EQ(c.capture.max_png_bytes, base.capture.max_png_bytes);
            CHECK_EQ(c.paths.app_catalog, base.paths.app_catalog);
        }
    }
}

void testToJsonAndDescribeNoSecrets() {
    DesktopConfig c;
    c.security.protected_window_patterns = "Ariadne, console";
    Json j = c.toJson();
    CHECK(j.isObject());
    std::string text = j.serialize();
    // Reparse of toJson output must succeed (shape is loadable).
    std::string err;
    CHECK(DesktopConfig::loadFromString(text, err).isOk());

    std::string desc = c.describe();
    CHECK(!desc.empty());
    CHECK(desc.find(":0") != std::string::npos);
    CHECK(desc.find("approve_secret") != std::string::npos);
    // describe() is a summary: it must not dump raw config or any payload.
    CHECK(desc.find("protected_window_patterns=2") != std::string::npos);
}

void testLoadFileRoundtrip() {
    std::string dir = ddtest::scratchDir("config");
    std::string path = dir + "/config.json";
    {
        std::ofstream out(path, std::ios::binary);
        out << kFullJson;
    }
    std::string err;
    auto r = DesktopConfig::loadFile(path, err);
    CHECK(r.isOk());
    if (r.isOk()) {
        CHECK_EQ(r.value().display.x_display, std::string(":1"));
        CHECK(r.value().security.approval_mode == ApprovalMode::auto_all);
    }

    // Malformed file -> InvalidRequest.
    std::string bad = dir + "/bad.json";
    {
        std::ofstream out(bad, std::ios::binary);
        out << "{\"display\": {\"x_display\": 5}}";
    }
    r = DesktopConfig::loadFile(bad, err);
    CHECK(!r.isOk());
    CHECK(r.code() == ErrorCode::InvalidRequest);
}

}  // namespace

int main() {
    testDefaultsAndMissingFile();
    testStrictRejection();
    testValidFullParse();
    testRoundtrip();
    testToJsonAndDescribeNoSecrets();
    testLoadFileRoundtrip();
    return ddtest::finish("config");
}