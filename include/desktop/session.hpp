// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

#pragma once
// SessionSupervisor — owns the Xvfb / D-Bus / i3 / x11vnc child stack
// (PLAN.md §4.3).
//
// Ownership/contract:
//  - Single-threaded: no std::mutex anywhere. start() blocks through the
//    bounded startup sequence; poll() is called from the daemon's poll() loop
//    for crash detection and bounded restarts.
//  - Every child has exactly one owner and is reaped here (waitpid).
//  - Children are launched with posix_spawn + explicit argv/envp only;
//    never /bin/sh -c, never model-generated command strings.
//  - stop() terminates in reverse launch order: SIGTERM, SIGKILL after 2s,
//    then reaps everything. After stop() the object is inert.

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

#include <sys/types.h>

#include "desktop/errors.hpp"

namespace desktop {

enum class HealthState {
    Starting,  // startup sequence in progress or restarting
    Ready,     // full stack up and verified
    Failed,    // bounded restarts exhausted; permanent
};

inline const char* healthStateToString(HealthState s) {
    switch (s) {
        case HealthState::Starting: return "STARTING";
        case HealthState::Ready: return "READY";
        case HealthState::Failed: return "FAILED";
    }
    return "FAILED";
}

struct SupervisorConfig {
    int display = 0;                                  // Xvfb display number :<n>
    std::string runtime_dir = "/run/ariadne";         // XDG_RUNTIME_DIR + sockets
    std::string i3_config = "/etc/ariadne-desktop/i3.config";
    std::string screen = "1600x1000x24";
    bool vnc_enabled = true;                          // x11vnc step (human viewer)
    int vnc_port = 5900;
    int startup_timeout_seconds = 30;                 // whole-sequence bound
    int max_restarts = 2;                             // bounded crash recovery
};

// One tracked child process. Roles are the launch order; stop() reverses it.
struct ChildHandle {
    enum Role { Xauth, Xvfb, Dbus, I3, Vnc };
    Role role = Xvfb;
    pid_t pid = -1;
    bool reaped = true;   // true when exited and waitpid()ed (or never spawned)
    int exit_status = 0;
};

class SessionSupervisor {
public:
    explicit SessionSupervisor(SupervisorConfig cfg);
    ~SessionSupervisor();  // guarantees stop()

    // Blocking startup sequence (PLAN.md §4.3 steps 1-11). Bounded by
    // cfg.startup_timeout_seconds. Returns NotReady/Unavailable on failure
    // with health=Failed.
    DesktopResult<void> start();

    // Reverse-order shutdown: SIGTERM all, SIGKILL after 2s, reap all.
    void stop();

    // Event-loop tick: waitpid(WNOHANG) all children, detect crashes, apply
    // the bounded restart policy (max_restarts, 1s/2s backoff). Never blocks
    // longer than the restart backoff.
    void poll();

    HealthState health() const { return health_; }
    const std::string& dbusAddress() const { return dbus_address_; }
    int display() const { return cfg_.display; }
    int restartCount() const { return restarts_; }

    // Number of spawned-but-not-yet-reaped children (tests assert 0 after
    // stop()).
    std::size_t childCount() const;
    // pid of the tracked process in role `r`, or -1 when none is tracked.
    // Lets tests kill a specific child and drive crash recovery.
    int pidFor(ChildHandle::Role r) const;

    // True if a binary is reachable on PATH (used by tests to skip).
    static bool binaryExists(const std::string& name);

private:
    struct Env {
        std::vector<std::string> store;
        std::vector<char*> ptrs;
        void add(const std::string& key, const std::string& value);
        void finish();
    };

    // Spawn one child with explicit argv+envp; returns pid or -1.
    pid_t spawn(ChildHandle::Role role, const std::vector<std::string>& argv,
                const std::vector<std::string>& env_pairs);

    // Resolve a bare program name to an absolute path by searching the PATH
    // given in env_pairs (falling back to the parent's PATH). glibc
    // posix_spawn does NOT search PATH — a bare name is execve'd relative to
    // cwd and fails with ENOENT — so spawn() resolves argv[0] first.
    // Returns empty string when not found.
    static std::string resolveBinary(const std::string& name,
                                     const std::vector<std::string>& env_pairs);

    // Wait for pid to exit (or timeout), reaping. Returns true if exited.
    bool waitExit(pid_t pid, int timeout_ms);

    // Kill one child: SIGTERM, up to 2s, then SIGKILL; reap.
    void terminate(ChildHandle& child);

    void stopAll();          // reverse-order terminate + reap
    static bool fileExists(const std::string& path);
    bool tcpProbe(int port, int timeout_ms) const;
    static void sleepMs(int ms);

    bool startSequence();    // steps 2-11 (runtime dir already created)
    // Step 6 of startSequence, factored out so handleCrash can restart i3
    // alone against a healthy Xvfb/D-Bus runtime (PLAN.md §8).
    bool startI3();
    void handleCrash(ChildHandle& dead);
    void reapDead();

    SupervisorConfig cfg_;
    HealthState health_ = HealthState::Starting;
    std::vector<ChildHandle> children_;   // launch order
    // Children reaped by reapDead() but not yet processed by handleCrash().
    // poll() drains this queue so crash handling never depends on reap order.
    std::deque<ChildHandle> deaths_;
    std::string dbus_address_;
    int restarts_ = 0;
    bool started_ = false;
    bool stopped_ = false;
};

}  // namespace desktop