// desktopd — native desktop daemon entry point.
//
// Designed to run as container PID 1 (PLAN.md §13): it is the only long-lived
// process, so it MUST reap orphans. It does so structurally: every child it
// owns is reaped by SessionSupervisor, and the supervisor's waitpid(-1)
// sweep in poll() also collects any orphan that gets reparented to it.
//
// Configuration comes entirely from the environment:
//   DESKTOPD_SOCKET       control socket path (default /run/ariadne/desktop.sock)
//   DESKTOPD_RUNTIME_DIR  runtime dir       (default /run/ariadne)
//   DESKTOPD_DISPLAY      X display number  (default 0)
//   DESKTOPD_I3_CONFIG    i3 config path    (default /etc/ariadne-desktop/i3.config)
//   DESKTOPD_SCREEN       Xvfb screen       (default 1600x1000x24)
//   DESKTOPD_NO_VNC       set (any value) to skip the x11vnc step

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "desktop/server.hpp"
#include "desktop/session.hpp"

namespace {

volatile std::sig_atomic_t g_stop_requested = 0;

void handleSignal(int) {
    g_stop_requested = 1;
}

std::string envOr(const char* name, const std::string& fallback) {
    const char* v = std::getenv(name);
    return (v && *v) ? std::string(v) : fallback;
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

    desktop::SupervisorConfig scfg;
    scfg.display = std::atoi(envOr("DESKTOPD_DISPLAY", "0").c_str());
    scfg.runtime_dir = envOr("DESKTOPD_RUNTIME_DIR", "/run/ariadne");
    scfg.i3_config = envOr("DESKTOPD_I3_CONFIG", "/etc/ariadne-desktop/i3.config");
    scfg.screen = envOr("DESKTOPD_SCREEN", "1600x1000x24");
    scfg.vnc_enabled = std::getenv("DESKTOPD_NO_VNC") == nullptr;

    desktop::SessionSupervisor supervisor(scfg);
    auto started = supervisor.start();
    if (!started.isOk()) {
        std::fprintf(stderr, "desktopd: session startup failed: %s\n",
                     started.message().c_str());
        // A bounded failure is still serviceable: report FAILED health.
    }

    desktop::ServerConfig ncfg;
    ncfg.socket_path = envOr("DESKTOPD_SOCKET",
                             scfg.runtime_dir + "/desktop.sock");
    desktop::DesktopServer server(supervisor, ncfg);
    auto bound = server.start();
    if (!bound.isOk()) {
        std::fprintf(stderr, "desktopd: server bind failed: %s\n",
                     bound.message().c_str());
        return 1;
    }

    std::fprintf(stderr, "desktopd: ready (display :%d, socket %s)\n",
                 scfg.display, ncfg.socket_path.c_str());

    while (!g_stop_requested) {
        supervisor.poll();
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
    supervisor.stop();
    return 0;
}