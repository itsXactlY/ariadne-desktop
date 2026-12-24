// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

// desktopd — native desktop daemon entry point (PLAN.md §13).
//
// Designed to run as container PID 1: it is the only long-lived process, so
// it MUST reap orphans. It does so structurally: every child it owns is
// reaped by SessionSupervisor, and the supervisor's waitpid(-1) sweep in
// poll() also collects any orphan that gets reparented to it.
//
// Lifecycle:
//   1. signals + SIGPIPE policy
//   2. load DesktopConfig (strict; missing file = safe defaults)
//   3. SessionSupervisor starts Xvfb / i3 / x11vnc
//   4. wait (bounded) for session READY, then DesktopCore::open(i3 socket)
//   5. DesktopServer + tool handler installed; serve loop pumps core events
//   6. SIGTERM/SIGINT -> core.close(), server.stop(), supervisor.stop()
//
// Configuration comes from the environment:
//   DESKTOPD_SOCKET       control socket path (default /run/ariadne/desktop.sock)
//   DESKTOPD_RUNTIME_DIR  runtime dir       (default /run/ariadne)
//   DESKTOPD_DISPLAY      X display number  (default 0)
//   DESKTOPD_I3_CONFIG    i3 config path    (default /etc/ariadne-desktop/i3.config)
//   DESKTOPD_SCREEN       Xvfb screen       (default 1600x1000x24)
//   DESKTOPD_NO_VNC       set (any value) to skip the x11vnc step
//   DESKTOPD_CONFIG       config manifest   (default /etc/ariadne-desktop/config.json)

#include <poll.h>
#include <signal.h>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "desktop/core.hpp"
#include "desktop/server.hpp"
#include "desktop/session.hpp"
#include "desktop/tool_handler.hpp"

namespace {

volatile std::sig_atomic_t g_stop_requested = 0;

void handleSignal(int) {
    g_stop_requested = 1;
}

std::string envOr(const char* name, const std::string& fallback) {
    const char* v = std::getenv(name);
    return (v && *v) ? std::string(v) : fallback;
}

// Bounded wait for the session to report READY (or terminal FAILED).
// Returns the health state reached; never blocks longer than deadline_ms.
desktop::HealthState waitReady(desktop::SessionSupervisor& supervisor,
                               int deadline_ms) {
    int waited = 0;
    const int step = 50;
    while (waited < deadline_ms) {
        desktop::HealthState h = supervisor.health();
        if (h == desktop::HealthState::Ready || h == desktop::HealthState::Failed) {
            return h;
        }
        supervisor.poll();
        ::poll(nullptr, 0, step);
        waited += step;
    }
    return supervisor.health();
}

}  // namespace

int main() {
    // SIGTERM/SIGINT -> clean stop.
    struct sigaction sa;
    std::memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handleSignal;
    sigaction(SIGTERM, &sa, nullptr);
    sigaction(SIGINT, &sa, nullptr);
    // Ignore SIGPIPE: all writes go through bounded loops that check errno.
    signal(SIGPIPE, SIG_IGN);

    // ── Config (§4.3): strict load; missing file falls back to defaults. ──
    desktop::DesktopConfig config;
    {
        const std::string cfg_path =
            envOr("DESKTOPD_CONFIG", "/etc/ariadne-desktop/config.json");
        std::string err;
        auto loaded = desktop::DesktopConfig::loadFile(cfg_path, err);
        if (loaded.isOk()) {
            config = loaded.value();
        } else {
            std::fprintf(stderr,
                         "desktopd: config load failed (%s); using defaults\n",
                         err.c_str());
        }
    }

    // ── Session: Xvfb / i3 / x11vnc child stack. ───────────────────────
    desktop::SupervisorConfig scfg;
    scfg.display = std::atoi(envOr("DESKTOPD_DISPLAY", "0").c_str());
    scfg.runtime_dir = envOr("DESKTOPD_RUNTIME_DIR", "/run/ariadne");
    scfg.i3_config = envOr("DESKTOPD_I3_CONFIG", "/etc/ariadne-desktop/i3.config");
    scfg.screen = envOr("DESKTOPD_SCREEN", "1600x1000x24");
    scfg.vnc_enabled = std::getenv("DESKTOPD_NO_VNC") == nullptr;

    // The supervisor owns the X cookie at <runtime_dir>/Xauthority (session
    // startup step 2); align the core's spawn env with it so catalog apps
    // launched via desktop_launch authenticate against the session Xvfb.
    config.display.xauthority_path = scfg.runtime_dir + "/Xauthority";

    desktop::SessionSupervisor supervisor(scfg);
    auto started = supervisor.start();
    if (!started.isOk()) {
        std::fprintf(stderr, "desktopd: session startup failed: %s\n",
                     started.message().c_str());
        // A bounded failure is still serviceable: report FAILED health.
    }

    // ── DesktopCore: one owner of window state (§4.2). ─────────────────
    desktop::DesktopCore core(config);
    bool core_ready = false;
    {
        const desktop::HealthState h = waitReady(supervisor, 30000);
        if (h == desktop::HealthState::Ready) {
            // i3 socket path pinned by the supervisor (I3SOCK, session.cpp).
            const std::string i3sock = scfg.runtime_dir + "/i3.sock";
            auto opened = core.open(i3sock);
            if (opened.isOk()) {
                core_ready = true;
                std::fprintf(stderr, "desktopd: core open on %s\n",
                             i3sock.c_str());
            } else {
                std::fprintf(stderr, "desktopd: core open failed: %s\n",
                             opened.message().c_str());
            }
        } else {
            std::fprintf(stderr,
                         "desktopd: session not ready (health=%s); "
                         "desktop tools disabled\n",
                         desktop::healthStateToString(h));
        }
    }

    // ── Server: wire protocol + tool dispatch. ─────────────────────────
    desktop::ServerConfig ncfg;
    ncfg.socket_path = envOr("DESKTOPD_SOCKET",
                             scfg.runtime_dir + "/desktop.sock");
    desktop::DesktopServer server(supervisor, ncfg);
    if (core_ready) {
        server.setHandler(desktop::makeToolHandler(core));
    }
    auto bound = server.start();
    if (!bound.isOk()) {
        std::fprintf(stderr, "desktopd: server bind failed: %s\n",
                     bound.message().c_str());
        core.close();
        return 1;
    }

    std::fprintf(stderr, "desktopd: ready (display :%d, socket %s, tools %s)\n",
                 scfg.display, ncfg.socket_path.c_str(),
                 core_ready ? "enabled" : "disabled");

    // ── Serve loop: reap children, pump X/i3 events, serve the socket. ──
    while (!g_stop_requested) {
        supervisor.poll();
        // FAILED: the stack is down for good — pumpEvents would only poke
        // dead sockets. Keep serving health=FAILED until signalled.
        if (core_ready && supervisor.health() != desktop::HealthState::Failed) {
            core.pumpEvents();
        }
        server.tick(50);
        if (supervisor.health() == desktop::HealthState::Failed) {
            // Permanent failure: keep serving health=FAILED until signalled,
            // but log once.
            static bool logged = false;
            if (!logged) {
                std::fprintf(stderr, "desktopd: session health=FAILED\n");
                logged = true;
            }
        }
    }

    std::fprintf(stderr, "desktopd: stopping\n");
    server.stop();
    core.close();
    supervisor.stop();
    return 0;
}