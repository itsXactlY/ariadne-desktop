// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

// SessionSupervisor implementation (see session.hpp, PLAN.md §4.3).
//
// Single-threaded: all waiting is done with waitpid(WNOHANG) + poll() sleeps.
// Children are spawned with posix_spawn and explicit argv/envp only.

#include "desktop/session.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace desktop {

namespace {

constexpr int kSleepTickMs = 20;

// Read 16 bytes from /dev/urandom and hex-encode (32 hex chars).
bool randomHex(std::string& out, std::size_t bytes) {
    unsigned char buf[64];
    if (bytes > sizeof(buf)) bytes = sizeof(buf);
    int fd = ::open("/dev/urandom", O_RDONLY);
    if (fd < 0) return false;
    std::size_t got = 0;
    while (got < bytes) {
        ssize_t n = ::read(fd, buf + got, bytes - got);
        if (n <= 0) break;
        got += static_cast<std::size_t>(n);
    }
    ::close(fd);
    if (got != bytes) return false;
    static const char* hex = "0123456789abcdef";
    out.clear();
    out.reserve(bytes * 2);
    for (std::size_t i = 0; i < bytes; ++i) {
        out.push_back(hex[buf[i] >> 4]);
        out.push_back(hex[buf[i] & 0xF]);
    }
    return true;
}

// Log which startup step failed, with errno context. startSequence routes every
// failure through this so the generic "sequence failed" is never reported
// without the failing step. Returns false for use as `return failAt(...)`.
bool failAt(const char* step, const std::string& detail = {}) {
    std::fprintf(stderr, "desktopd: startup failed at step '%s'%s (errno %d: %s)\n",
                 step, detail.empty() ? "" : (": " + detail).c_str(),
                 errno, std::strerror(errno));
    return false;
}

}  // namespace

// ---- Env helper -----------------------------------------------------------

void SessionSupervisor::Env::add(const std::string& key, const std::string& value) {
    store.push_back(key + "=" + value);
}

void SessionSupervisor::Env::finish() {
    ptrs.clear();
    for (auto& s : store) ptrs.push_back(const_cast<char*>(s.c_str()));
    ptrs.push_back(nullptr);
}

// ---- Small filesystem/socket helpers ---------------------------------------

bool SessionSupervisor::fileExists(const std::string& path) {
    struct stat st;
    return ::stat(path.c_str(), &st) == 0;
}

bool SessionSupervisor::tcpProbe(int port, int timeout_ms) const {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return false;
    int flags = ::fcntl(fd, F_GETFL, 0);
    ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    struct sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(port));
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int rc = ::connect(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr));
    if (rc == 0) { ::close(fd); return true; }
    if (errno != EINPROGRESS) { ::close(fd); return false; }
    struct pollfd pfd { fd, POLLOUT, 0 };
    rc = ::poll(&pfd, 1, timeout_ms);
    bool ok = rc > 0 && (pfd.revents & POLLOUT);
    if (ok) {
        int soerr = 0;
        socklen_t len = sizeof(soerr);
        ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &len);
        ok = soerr == 0;
    }
    ::close(fd);
    return ok;
}

void SessionSupervisor::sleepMs(int ms) {
    struct pollfd pfd;
    pfd.fd = -1;
    pfd.events = 0;
    ::poll(&pfd, 0, ms);
}

bool SessionSupervisor::binaryExists(const std::string& name) {
    if (name.find('/') != std::string::npos) return fileExists(name);
    const char* path = ::getenv("PATH");
    if (!path) path = "/usr/bin:/bin";
    std::string p(path);
    std::size_t start = 0;
    for (;;) {
        std::size_t sep = p.find(':', start);
        std::string dir = p.substr(start, sep == std::string::npos ? sep : sep - start);
        if (dir.empty()) dir = ".";
        if (fileExists(dir + "/" + name) && ::access((dir + "/" + name).c_str(), X_OK) == 0)
            return true;
        if (sep == std::string::npos) break;
        start = sep + 1;
    }
    return false;
}

std::string SessionSupervisor::resolveBinary(const std::string& name,
                                             const std::vector<std::string>& env_pairs) {
    if (name.find('/') != std::string::npos) return name;
    // Prefer the PATH the child will actually see, then fall back to the
    // parent's PATH.
    std::string path;
    for (const auto& kv : env_pairs) {
        if (kv.compare(0, 5, "PATH=") == 0) { path = kv.substr(5); break; }
    }
    if (path.empty()) {
        const char* sys = ::getenv("PATH");
        path = sys ? sys : "/usr/bin:/bin";
    }
    std::size_t start = 0;
    for (;;) {
        std::size_t sep = path.find(':', start);
        std::string dir = path.substr(start, sep == std::string::npos ? sep : sep - start);
        if (dir.empty()) dir = ".";
        std::string candidate = dir + "/" + name;
        if (fileExists(candidate) && ::access(candidate.c_str(), X_OK) == 0)
            return candidate;
        if (sep == std::string::npos) break;
        start = sep + 1;
    }
    return {};
}

// ---- Child lifecycle --------------------------------------------------------

pid_t SessionSupervisor::spawn(ChildHandle::Role role,
                               const std::vector<std::string>& argv,
                               const std::vector<std::string>& env_pairs) {
    if (argv.empty()) return -1;
    // glibc posix_spawn does not search PATH for a bare program name; resolve
    // argv[0] to an absolute path first so exec is deterministic.
    std::string resolved = resolveBinary(argv[0], env_pairs);
    if (resolved.empty()) { errno = ENOENT; return -1; }
    Env env;
    for (const auto& kv : env_pairs) {
        std::size_t eq = kv.find('=');
        if (eq == std::string::npos) continue;
        env.add(kv.substr(0, eq), kv.substr(eq + 1));
    }
    env.finish();

    std::vector<std::string> full_argv;
    full_argv.push_back(std::move(resolved));
    for (std::size_t i = 1; i < argv.size(); ++i) full_argv.push_back(argv[i]);

    std::vector<char*> cargv;
    cargv.reserve(full_argv.size() + 1);
    for (const auto& a : full_argv) cargv.push_back(const_cast<char*>(a.c_str()));
    cargv.push_back(nullptr);

    posix_spawn_file_actions_t actions;
    ::posix_spawn_file_actions_init(&actions);
    posix_spawnattr_t attr;
    ::posix_spawnattr_init(&attr);
    // Children must not receive signals intended for the daemon (PID 1 case).
    ::posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK);
    sigset_t block_all, empty;
    ::sigemptyset(&block_all);
    ::sigemptyset(&empty);
    ::posix_spawnattr_setsigmask(&attr, &block_all);
    ::posix_spawnattr_setsigdefault(&attr, &empty);

    pid_t pid = -1;
    int rc = ::posix_spawn(&pid, cargv[0], &actions, &attr, cargv.data(), env.ptrs.data());
    ::posix_spawn_file_actions_destroy(&actions);
    ::posix_spawnattr_destroy(&attr);
    if (rc != 0) return -1;

    ChildHandle h;
    h.role = role;
    h.pid = pid;
    h.reaped = false;
    children_.push_back(h);
    return pid;
}

bool SessionSupervisor::waitExit(pid_t pid, int timeout_ms) {
    int waited = 0;
    while (waited <= timeout_ms) {
        int status = 0;
        pid_t r = ::waitpid(pid, &status, WNOHANG);
        if (r == pid) {
            for (auto& c : children_) {
                if (c.pid == pid) {
                    c.reaped = true;
                    c.exit_status = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
                }
            }
            return true;
        }
        if (r < 0) return true;  // ECHILD or error: treat as gone
        sleepMs(kSleepTickMs);
        waited += kSleepTickMs;
    }
    return false;
}

void SessionSupervisor::terminate(ChildHandle& child) {
    if (child.pid <= 0 || child.reaped) return;
    ::kill(child.pid, SIGTERM);
    if (!waitExit(child.pid, 2000)) {
        ::kill(child.pid, SIGKILL);
        waitExit(child.pid, 2000);
    }
    child.reaped = true;
}

void SessionSupervisor::stopAll() {
    // Reverse launch order: VNC, I3, Dbus, Xvfb.
    for (auto it = children_.rbegin(); it != children_.rend(); ++it) terminate(*it);
    children_.clear();
}

void SessionSupervisor::reapDead() {
    // Reap only this supervisor's own children. waitpid(-1) would also steal
    // the deaths of any other SessionSupervisor sharing the process (the
    // integration test runs two), and a stolen reap is lost for good: the pid
    // is gone before the owning supervisor can attribute it, so that child's
    // crash never fires and its health never transitions. Every live child is
    // tracked in children_ (spawn() pushes immediately; the xauth helper is
    // reaped synchronously and erased), so per-pid reaping misses nothing.
    int status = 0;
    for (auto& c : children_) {
        if (c.reaped || c.pid <= 0) continue;
        const pid_t r = ::waitpid(c.pid, &status, WNOHANG);
        if (r != c.pid) continue;
        c.reaped = true;
        c.exit_status = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        // Queue for handleCrash(): once reaped, the handle is no longer
        // distinguishable by poll()'s !reaped scan, so crash handling must not
        // depend on reap order.
        deaths_.push_back(c);
    }
}

std::size_t SessionSupervisor::childCount() const {
    std::size_t n = 0;
    for (const auto& c : children_) if (!c.reaped) ++n;
    return n;
}

int SessionSupervisor::pidFor(ChildHandle::Role r) const {
    for (const auto& c : children_) {
        if (!c.reaped && c.role == r) return static_cast<int>(c.pid);
    }
    return -1;
}

// ---- Startup sequence (PLAN.md §4.3) ----------------------------------------

DesktopResult<void> SessionSupervisor::start() {
    if (started_) return DesktopResult<void>::makeOk();
    stopped_ = false;
    restarts_ = 0;
    health_ = HealthState::Starting;

    // Step 1: create runtime directory (0700, i3 requires this for XDG_RUNTIME_DIR).
    if (::mkdir(cfg_.runtime_dir.c_str(), 0700) != 0 && errno != EEXIST) {
        health_ = HealthState::Failed;
        return DesktopResult<void>::makeError(
            ErrorCode::Unavailable, "cannot create runtime dir " + cfg_.runtime_dir);
    }
    ::chmod(cfg_.runtime_dir.c_str(), 0700);

    if (startSequence()) {
        started_ = true;
        health_ = HealthState::Ready;
        return DesktopResult<void>::makeOk();
    } else {
        stopAll();
        health_ = HealthState::Failed;
        return DesktopResult<void>::makeError(
            ErrorCode::NotReady, "session startup sequence failed");
    }
}

bool SessionSupervisor::startSequence() {
    const std::string rundir = cfg_.runtime_dir;
    const std::string cookie = rundir + "/Xauthority";
    const std::string display_arg = ":" + std::to_string(cfg_.display);
    const std::string xsock = "/tmp/.X11-unix/X" + std::to_string(cfg_.display);
    const std::string i3sock = rundir + "/i3.sock";
    const int deadline_s = cfg_.startup_timeout_seconds;
    (void)deadline_s;

    // Step 2: generate Xauthority cookie (32 hex chars, natively generated).
    // NOTE: PLAN.md §4.3 suggests `xauth generate`, but generate needs a
    // running X server to query — impossible before Xvfb exists. `xauth add`
    // with a natively generated key writes the same MIT-MAGIC-COOKIE-1 entry
    // and keeps the required ordering (cookie first, Xvfb second).
    std::string hex;
    if (!randomHex(hex, 16)) return failAt("xauth:random-hex");
    ::unlink(cookie.c_str());
    // Pre-create the authority file empty: xauth prints a stderr warning when
    // the target file does not exist (exit code stays 0, but the noise lands
    // in the container log). An empty file is a valid empty authority store.
    {
        int fd = ::open(cookie.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0600);
        if (fd >= 0) ::close(fd);
    }
    {
        std::vector<std::string> argv = {
            "xauth", "-f", cookie, "add", display_arg, "MIT-MAGIC-COOKIE-1", hex};
        std::vector<std::string> env = {"PATH=/usr/bin:/bin"};
        pid_t pid = spawn(ChildHandle::Xauth, argv, env);
        if (pid < 0) return failAt("xauth:spawn");
        if (!waitExit(pid, 5000)) {
            ::kill(pid, SIGKILL);
            waitExit(pid, 1000);
            return failAt("xauth:timeout");
        }
        int xauth_rc = 0;
        for (const auto& c : children_)
            if (c.pid == pid) xauth_rc = c.exit_status;
        if (xauth_rc != 0)
            return failAt("xauth:exit-nonzero", "rc=" + std::to_string(xauth_rc));
        // xauth child is reaped by waitExit; drop it from the tracked list.
        children_.erase(
            std::remove_if(children_.begin(), children_.end(),
                           [](const ChildHandle& c) { return c.role == ChildHandle::Xauth; }),
            children_.end());
    }
    if (!fileExists(cookie)) return failAt("xauth:cookie-missing");

    // Step 3: start Xvfb.
    {
        std::vector<std::string> argv = {
            "Xvfb", display_arg, "-screen", "0", cfg_.screen,
            "-nolisten", "tcp", "-noreset", "-auth", cookie};
        std::vector<std::string> env = {"PATH=/usr/bin:/bin"};
        pid_t pid = spawn(ChildHandle::Xvfb, argv, env);
        if (pid < 0) return failAt("xvfb:spawn");
        // Step 4: verify X readiness = X11 lock socket exists + child alive
        // (bounded 10s; Xvfb death during startup is a hard failure).
        bool ready = false;
        for (int t = 0; t < 10000; t += kSleepTickMs) {
            bool alive = false;
            for (auto& c : children_) {
                if (c.role != ChildHandle::Xvfb || c.reaped) continue;
                int status = 0;
                if (::waitpid(c.pid, &status, WNOHANG) == c.pid) c.reaped = true;
                else alive = true;
            }
            if (!alive) return failAt("xvfb:died-during-startup");
            // xsock alone is not proof of readiness: a foreign X server may
            // own this display number (stale lock, concurrent session). Only
            // trust the socket while our own Xvfb is still alive; i3's
            // cookie auth is the final arbiter if this is ever too lax.
            if (fileExists(xsock)) { ready = true; break; }
            sleepMs(kSleepTickMs);
        }
        if (!ready) return failAt("xvfb:socket-timeout");
    }

    // Step 5: session D-Bus; capture printed address.
    {
        std::string bus_path = rundir + "/bus";
        ::unlink(bus_path.c_str());
        int pfd[2];
        if (::pipe(pfd) != 0) return failAt("dbus:pipe");
        ::fcntl(pfd[0], F_SETFL, O_NONBLOCK);

        std::vector<std::string> argv = {
            "dbus-daemon", "--session",
            "--address=unix:path=" + bus_path,
            "--print-address=1"};
        std::vector<std::string> env = {"PATH=/usr/bin:/bin"};

        posix_spawn_file_actions_t actions;
        ::posix_spawn_file_actions_init(&actions);
        ::posix_spawn_file_actions_adddup2(&actions, pfd[1], STDOUT_FILENO);
        ::posix_spawn_file_actions_addclose(&actions, pfd[0]);
        ::posix_spawn_file_actions_addclose(&actions, pfd[1]);
        posix_spawnattr_t attr;
        ::posix_spawnattr_init(&attr);
        sigset_t block_all, empty;
        ::sigemptyset(&block_all);
        ::sigemptyset(&empty);
        ::posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK);
        ::posix_spawnattr_setsigmask(&attr, &block_all);
        ::posix_spawnattr_setsigdefault(&attr, &empty);

        // Same bare-name constraint as spawn(): resolve before posix_spawn.
        std::string dbus_bin = resolveBinary(argv[0], env);
        if (dbus_bin.empty()) {
            ::close(pfd[0]); ::close(pfd[1]);
            return failAt("dbus:binary-not-found");
        }
        std::vector<char*> cargv;
        cargv.push_back(const_cast<char*>(dbus_bin.c_str()));
        for (std::size_t i = 1; i < argv.size(); ++i)
            cargv.push_back(const_cast<char*>(argv[i].c_str()));
        cargv.push_back(nullptr);
        Env envbuf;
        for (const auto& kv : env) {
            std::size_t eq = kv.find('=');
            envbuf.add(kv.substr(0, eq), kv.substr(eq + 1));
        }
        envbuf.finish();

        pid_t pid = -1;
        int rc = ::posix_spawn(&pid, cargv[0], &actions, &attr, cargv.data(), envbuf.ptrs.data());
        ::posix_spawn_file_actions_destroy(&actions);
        ::posix_spawnattr_destroy(&attr);
        ::close(pfd[1]);
        if (rc != 0) { ::close(pfd[0]); return failAt("dbus:spawn", "rc=" + std::to_string(rc)); }

        ChildHandle h;
        h.role = ChildHandle::Dbus;
        h.pid = pid;
        h.reaped = false;
        children_.push_back(h);

        // Bounded read of the printed address (first line), then wait for EOF.
        std::string captured;
        char chunk[512];
        for (int t = 0; t < 5000; t += kSleepTickMs) {
            ssize_t n = ::read(pfd[0], chunk, sizeof(chunk));
            if (n > 0) {
                captured.append(chunk, static_cast<std::size_t>(n));
                std::size_t nl = captured.find('\n');
                if (nl != std::string::npos) {
                    dbus_address_ = captured.substr(0, nl);
                    break;
                }
            } else if (n == 0) {
                break;
            }
            sleepMs(kSleepTickMs);
        }
        ::close(pfd[0]);
        if (dbus_address_.empty()) {
            // dbus-daemon may have died after printing; check.
            for (auto& c : children_)
                if (c.role == ChildHandle::Dbus) {
                    int status = 0;
                    if (::waitpid(c.pid, &status, WNOHANG) == c.pid) c.reaped = true;
                }
            return failAt("dbus:address-empty");
        }
        if (!fileExists(bus_path)) return failAt("dbus:bus-socket-missing");
    }

    // Step 6: start i3 with pinned I3SOCK. NOTE: i3 reads the env var
    // "I3SOCK" (main.c: getenv("I3SOCK")); "I3SOCKET" is silently ignored,
    // which would drop us onto $XDG_RUNTIME_DIR/i3/ipc-socket.<pid> and make
    // the readiness probe watch a socket i3 never creates. Factored into
    // startI3() so handleCrash can restart i3 alone.
    if (!startI3()) return false;

    // Step 8/9: x11vnc (optional: skipped when disabled, when the binary is
    // missing, or when no auth file has been provisioned — §17.10 requires the
    // VNC service to be authenticated).
    if (cfg_.vnc_enabled && binaryExists("x11vnc")) {
        const std::string passwd = rundir + "/vnc.passwd";
        if (!fileExists(passwd)) {
            // §17.10: "The VNC service is authenticated and bound to host
            // loopback only." Refuse to start an unauthenticated VNC endpoint.
            // The operator provisions a password explicitly; until then the
            // desktop runs headless — the control socket and i3 remain fully
            // functional, and VNC can be enabled by dropping vnc.passwd into
            // the runtime dir and restarting the pod.
            std::fprintf(stderr,
                         "desktopd: VNC enabled but %s is missing — VNC NOT started "
                         "(§17.10 requires authentication). Provision with: "
                         "x11vnc -storepasswd <pass> %s, then restart the pod.\n",
                         passwd.c_str(), passwd.c_str());
        } else {
            // NOTE on binding: we deliberately do NOT pass -localhost. Under
            // podman pasta networking, `podman run -p 127.0.0.1:H:C` forwards
            // to the container's *routable* address (169.254.1.2), not its
            // loopback; a service bound to 127.0.0.1 inside the container is
            // therefore unreachable through the forward and the host viewer gets
            // a reset (the "read: ... zurueckgesetzt (104)" dialog). The §17.10
            // "bound to host loopback only" guarantee is enforced by the publish
            // spec (127.0.0.1:5900:5900) and the container isolation (userns,
            // read-only rootfs, no host X socket), not by x11vnc's bind address.
            // Authentication is still mandatory via -rfbauth above.
            std::vector<std::string> argv = {
                "x11vnc", "-display", display_arg,
                "-rfbport", std::to_string(cfg_.vnc_port),
                "-viewonly", "-forever", "-shared",
                "-rfbauth", passwd};
            std::vector<std::string> env = {
                "PATH=/usr/bin:/bin",
                "DISPLAY=" + display_arg,
                "XAUTHORITY=" + cookie,
            };
            pid_t pid = spawn(ChildHandle::Vnc, argv, env);
            if (pid < 0) return failAt("vnc:spawn");
            // Verify VNC readiness = TCP connect to 127.0.0.1:<port> (bounded 5s).
            bool ready = false;
            for (int t = 0; t < 5000; t += kSleepTickMs) {
                if (tcpProbe(cfg_.vnc_port, 200)) { ready = true; break; }
                for (auto& c : children_) {
                    if (c.role == ChildHandle::Vnc && !c.reaped) {
                        int status = 0;
                        if (::waitpid(c.pid, &status, WNOHANG) == c.pid) c.reaped = true;
                    }
                }
                sleepMs(kSleepTickMs);
            }
            if (!ready) {
                // VNC is the human-viewer convenience; a missing VNC server does
                // not make the desktop unusable. Log and continue.
                std::fprintf(stderr,
                             "desktopd: x11vnc did not become ready; continuing without VNC\n");
                for (auto& c : children_)
                    if (c.role == ChildHandle::Vnc) terminate(c);
            }
        }
    }

    // Step 11 handled by start(): health = READY.
    return true;
}

// Start i3 against the existing runtime: DISPLAY/XAUTHORITY/XDG_RUNTIME_DIR
// derive from cfg_, DBUS_SESSION_BUS_ADDRESS from the captured session bus,
// I3SOCK pinned so the core connects to the socket i3 actually listens on.
// Shared by startSequence (step 6) and handleCrash (i3-only restart).
bool SessionSupervisor::startI3() {
    const std::string rundir = cfg_.runtime_dir;
    const std::string cookie = rundir + "/Xauthority";
    const std::string display_arg = ":" + std::to_string(cfg_.display);
    const std::string i3sock = rundir + "/i3.sock";
    // Drop a stale socket from the previous i3 generation: i3 (re)creates it.
    ::unlink(i3sock.c_str());

    std::vector<std::string> argv = {"i3", "-c", cfg_.i3_config};
    std::vector<std::string> env = {
        "PATH=/usr/bin:/bin",
        "HOME=/var/lib/ariadne",
        "DISPLAY=" + display_arg,
        "XAUTHORITY=" + cookie,
        "XDG_RUNTIME_DIR=" + rundir,
        "DBUS_SESSION_BUS_ADDRESS=" + dbus_address_,
        "I3SOCK=" + i3sock,
    };
    pid_t pid = spawn(ChildHandle::I3, argv, env);
    if (pid < 0) return failAt("i3:spawn");
    // Verify i3 readiness = I3SOCK exists (bounded 10s); i3 death during
    // startup is a hard failure for this start attempt.
    bool ready = false;
    for (int t = 0; t < 10000; t += kSleepTickMs) {
        if (fileExists(i3sock)) { ready = true; break; }
        for (auto& c : children_) {
            if (c.role == ChildHandle::I3 && !c.reaped) {
                int status = 0;
                if (::waitpid(c.pid, &status, WNOHANG) == c.pid) {
                    c.reaped = true;
                    return failAt("i3:died-during-startup");
                }
            }
        }
        sleepMs(kSleepTickMs);
    }
    if (!ready) return failAt("i3:socket-timeout");
    return true;
}

// ---- Crash detection / bounded restart --------------------------------------

void SessionSupervisor::handleCrash(ChildHandle& dead) {
    // VNC loss is tolerated: the human-viewer convenience is not the desktop
    // (a missing x11vnc never blocks startup either).
    if (dead.role == ChildHandle::Vnc) return;

    if (dead.role == ChildHandle::I3) {
        // i3-only restart: Xvfb, D-Bus and the VNC bridge are healthy.
        // Respawning the whole stack would collide with the live Xvfb on the
        // same display number, so restart i3 alone against the existing
        // runtime (cookie, D-Bus address, I3SOCK).
        if (restarts_ >= cfg_.max_restarts) {
            std::fprintf(stderr,
                         "desktopd: restart budget exhausted (%d); health=FAILED\n",
                         cfg_.max_restarts);
            health_ = HealthState::Failed;
            stopAll();  // FAILED holds no display and no sockets
            return;
        }
        ++restarts_;
        health_ = HealthState::Starting;
        const int backoff_ms = 1000 * restarts_;
        std::fprintf(stderr, "desktopd: i3 died; restarting i3 (%d/%d) after %dms\n",
                     restarts_, cfg_.max_restarts, backoff_ms);
        sleepMs(backoff_ms);
        if (!startI3()) {
            stopAll();
            health_ = HealthState::Failed;
        } else {
            health_ = HealthState::Ready;
        }
        return;
    }

    // Xvfb or session D-Bus death: everything above the dead layer goes with
    // it (terminate() skips already-reaped children), then a full restart.
    // Stop dependents (VNC, i3, dbus) — Xvfb itself is already dead.
    for (auto it = children_.rbegin(); it != children_.rend(); ++it) {
        if (it->pid == dead.pid || it->role == ChildHandle::Vnc ||
            it->role == ChildHandle::I3 || it->role == ChildHandle::Dbus) {
            terminate(*it);
        }
    }
    children_.clear();

    if (restarts_ >= cfg_.max_restarts) {
        std::fprintf(stderr,
                     "desktopd: restart budget exhausted (%d); health=FAILED\n",
                     cfg_.max_restarts);
        health_ = HealthState::Failed;
        return;
    }
    ++restarts_;
    health_ = HealthState::Starting;
    // Backoff: 1s after first crash, 2s after second (bounded, never unbounded).
    int backoff_ms = 1000 * restarts_;
    std::fprintf(stderr, "desktopd: %s died; restarting stack (%d/%d) after %dms\n",
                 dead.role == ChildHandle::Xvfb ? "Xvfb" : "dbus-daemon",
                 restarts_, cfg_.max_restarts, backoff_ms);
    sleepMs(backoff_ms);
    if (!startSequence()) {
        stopAll();
        health_ = HealthState::Failed;
    } else {
        health_ = HealthState::Ready;
    }
}

void SessionSupervisor::poll() {
    if (!started_ || stopped_) return;
    reapDead();
    // Drain the deaths queue: one queued death per tick (handleCrash may
    // restart the stack, which replaces children_, so process at most one
    // event before returning). Entries whose pid is no longer tracked are
    // stale — a restart already replaced the stack underneath them.
    while (!deaths_.empty()) {
        ChildHandle dead = deaths_.front();
        deaths_.pop_front();
        bool tracked = false;
        for (const auto& c : children_)
            if (c.pid == dead.pid) tracked = true;
        if (!tracked) continue;
        handleCrash(dead);
        return;  // one crash per poll tick
    }
}

// ---- Shutdown ----------------------------------------------------------------

void SessionSupervisor::stop() {
    if (stopped_) return;
    stopped_ = true;
    started_ = false;
    stopAll();
}

SessionSupervisor::SessionSupervisor(SupervisorConfig cfg) : cfg_(std::move(cfg)) {}

SessionSupervisor::~SessionSupervisor() {
    stop();
}

}  // namespace desktop