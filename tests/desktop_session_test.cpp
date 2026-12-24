// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

// SessionSupervisor integration test (PLAN.md §4.3).
//
// Starts a real supervisor on display 98 inside the DD_TEST_TMP scratch dir.
// Skips gracefully (prints SKIP, exit 0) when Xvfb, i3, xauth or dbus-daemon
// are missing. When run, asserts the startup sequence reaches READY or a
// clean bounded failure within 20s, and that stop() leaves zero children.

#include <cstdio>
#include <cstdlib>
#include <string>

#include <unistd.h>

#include "desktop/session.hpp"
#include "test_common.hpp"

using namespace desktop;

namespace {

bool skipIfMissing() {
    const char* required[] = {"Xvfb", "i3", "xauth", "dbus-daemon"};
    for (const char* b : required) {
        if (!SessionSupervisor::binaryExists(b)) {
            std::printf("SKIP: %s not found on PATH\n", b);
            return true;
        }
    }
    return false;
}

}  // namespace

int main() {
    if (skipIfMissing()) return 0;

    std::string scratch = ddtest::scratchDir("session");

    // Minimal i3 config (empty is valid).
    std::string i3config = scratch + "/i3.config";
    {
        FILE* f = std::fopen(i3config.c_str(), "w");
        CHECK(f != nullptr);
        if (f) {
            // i3 >= 4.22 rejects a config without the required `font` option.
            std::fputs("# desktopd session test config\n"
                       "font pango:monospace 10\n", f);
            std::fclose(f);
        }
    }

    SupervisorConfig cfg;
    cfg.display = 98;
    cfg.runtime_dir = scratch + "/run";
    cfg.i3_config = i3config;
    cfg.screen = "800x600x24";
    cfg.vnc_enabled = false;  // x11vnc is optional on test hosts
    cfg.startup_timeout_seconds = 20;
    cfg.max_restarts = 2;

    SessionSupervisor supervisor(cfg);
    auto result = supervisor.start();

    // Within 20s: either READY, or a clean bounded failure (health=FAILED).
    if (result.isOk()) {
        CHECK(supervisor.health() == HealthState::Ready);
        CHECK(supervisor.childCount() > 0);  // Xvfb + dbus + i3 tracked
        std::printf("note: session reached READY (i3 sock: %s)\n",
                    (scratch + "/run/i3.sock").c_str());
    } else {
        CHECK(supervisor.health() == HealthState::Failed);
        std::printf("note: startup failed cleanly: %s\n", result.message().c_str());
    }

    supervisor.stop();
    CHECK(supervisor.childCount() == 0);  // every child reaped

    return ddtest::finish("desktop_session");
}