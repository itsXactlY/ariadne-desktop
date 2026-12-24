// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

// integration_test.cpp — PLAN.md §16: the end-to-end gate.
//
// One process, the full stack, mirroring desktopd_main:
//   SessionSupervisor (Xvfb on a probed private display + i3, VNC off)
//     -> DesktopCore (i3 IPC, catalog, capture, XTEST input)
//     -> DesktopServer + makeToolHandler on a scratch UDS
//     -> DesktopClient drives every action over the wire.
//
// Happy path (§16): status -> launch(counter fixture) -> wait for window ->
// screenshot -> focus -> type -> grounded click -> counter redraw verified by
// pixel diff of the window's counter band -> grounded second click -> scroll
// -> close -> fixture exits, no orphans.
//
// Failure paths: stale grounding (stale_session), unknown window (not_found),
// oversize capture limit (protocol_error), serialized concurrent requests,
// i3 crash -> bounded restart -> recovery, Xvfb crash with zero restart
// budget -> FAILED, stop() reaps every child.
//
// Private displays :80-:94 are probed and used by this test; the host :0
// (operator's i3 — untouchable) and the :95-:99 band used by the other
// X-owning tests are never touched. Skips cleanly (exit 0) if a required
// binary is missing or no two free private displays can be probed.

#include <png.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "desktop/client.hpp"
#include "desktop/core.hpp"
#include "desktop/server.hpp"
#include "desktop/session.hpp"
#include "desktop/tool_handler.hpp"
#include "test_common.hpp"

using namespace desktop;

namespace {

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------

long long nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void sleepMs(int ms) {
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

bool fileExists(const std::string& p) {
    struct stat st {};
    return ::stat(p.c_str(), &st) == 0;
}

bool writeFile(const std::string& path, const std::string& content) {
    FILE* f = std::fopen(path.c_str(), "w");
    if (!f) return false;
    std::fwrite(content.data(), 1, content.size(), f);
    std::fclose(f);
    return true;
}

// X display availability, by connect-probing /tmp/.X11-unix/X<N>:
//   connect succeeds      -> a live server holds the display
//   ENOENT                -> no socket file at all: free
//   ECONNREFUSED (stale)  -> socket file left by a killed Xvfb: free
// A hardcoded fileExists() check gets this wrong: a stale lock from a killed
// run SKIPs the gate forever, and fixed numbers collide with the other
// X-owning tests (capture :95-:99, input :96, session :98).
bool displayFree(int n) {
    const std::string path = "/tmp/.X11-unix/X" + std::to_string(n);
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return false;  // cannot probe: treat as occupied, conservatively
    struct sockaddr_un addr {};
    addr.sun_family = AF_UNIX;
    std::strncpy(addr.sun_path, path.c_str(), sizeof(addr.sun_path) - 1);
    const int rc = ::connect(fd, reinterpret_cast<struct sockaddr*>(&addr),
                             sizeof(addr));
    ::close(fd);
    return rc != 0;
}

// Up to `count` free display numbers from [lo, hi].
std::vector<int> pickFreeDisplays(int lo, int hi, int count) {
    std::vector<int> out;
    for (int n = lo; n <= hi && static_cast<int>(out.size()) < count; ++n) {
        if (displayFree(n)) out.push_back(n);
    }
    return out;
}

// Directory of this test's own executable — the fixture is built next to it
// by mk/desktop.mk ($(BUILD)/fixture_xapp).
std::string exeDir() {
    char buf[4096];
    const ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0) return ".";
    buf[n] = '\0';
    std::string p(buf);
    const std::size_t slash = p.rfind('/');
    return slash == std::string::npos ? "." : p.substr(0, slash);
}

std::string fixturePath() {
    const char* env = std::getenv("DD_FIXTURE");
    if (env != nullptr && env[0] != '\0') return env;
    return exeDir() + "/fixture_xapp";
}

// True while any process's argv[0] equals `exe` (the fixture is spawned with
// its absolute catalog path, so argv[0] is an exact match).
bool processRunning(const std::string& exe) {
    DIR* d = ::opendir("/proc");
    if (d == nullptr) return false;
    bool found = false;
    struct dirent* ent;
    while ((ent = ::readdir(d)) != nullptr) {
        char* end = nullptr;
        const long pid = std::strtol(ent->d_name, &end, 10);
        if (end == ent->d_name || *end != '\0' || pid <= 0) continue;
        const std::string cmdline =
            "/proc/" + std::string(ent->d_name) + "/cmdline";
        const int fd = ::open(cmdline.c_str(), O_RDONLY);
        if (fd < 0) continue;
        char buf[4096];
        const ssize_t n = ::read(fd, buf, sizeof(buf) - 1);
        ::close(fd);
        if (n <= 0) continue;
        buf[n] = '\0';
        // cmdline is NUL-separated; argv[0] is the first token.
        if (exe == buf) { found = true; break; }
    }
    ::closedir(d);
    return found;
}

// Decode a PNG from memory to RGBA8. Returns false on any libpng error.
bool decodePngRgba(const std::vector<std::uint8_t>& png,
                   std::vector<std::uint8_t>& rgba, int& width, int& height) {
    png_image img;
    std::memset(&img, 0, sizeof(img));
    img.version = PNG_IMAGE_VERSION;
    if (png_image_begin_read_from_memory(&img, png.data(),
                                         static_cast<png_size_t>(png.size())) == 0) {
        return false;
    }
    img.format = PNG_FORMAT_RGBA;
    const size_t len = static_cast<size_t>(PNG_IMAGE_SIZE(img));
    rgba.resize(len);
    if (len == 0 || rgba.data() == nullptr) return false;
    if (png_image_finish_read(&img, nullptr, rgba.data(), 0, nullptr) == 0) {
        return false;
    }
    width = static_cast<int>(img.width);
    height = static_cast<int>(img.height);
    return true;
}

// Compare the pixel bands [x0,x1) x [y0,y1) of two RGBA images of identical
// dimensions. True when at least one byte differs.
bool bandDiffers(const std::vector<std::uint8_t>& a,
                 const std::vector<std::uint8_t>& b, int w, int h,
                 int x0, int y0, int x1, int y1) {
    x0 = std::max(0, x0); y0 = std::max(0, y0);
    x1 = std::min(w, x1); y1 = std::min(h, y1);
    if (x1 <= x0 || y1 <= y0) return false;
    for (int y = y0; y < y1; ++y) {
        const std::uint8_t* ra = a.data() + (static_cast<std::size_t>(y) * w + x0) * 4;
        const std::uint8_t* rb = b.data() + (static_cast<std::size_t>(y) * w + x0) * 4;
        const int n = (x1 - x0) * 4;
        if (std::memcmp(ra, rb, static_cast<std::size_t>(n)) != 0) return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Wire helpers
// ---------------------------------------------------------------------------

Json callBody(const std::string& method, Json::Object params) {
    Json::Object body;
    body["method"] = Json::string(method);
    body["params"] = Json::object(std::move(params));
    return Json::object(std::move(body));
}

DesktopResult<Json> call(DesktopClient& c, const std::string& method,
                         Json::Object params,
                         std::vector<std::uint8_t>* binary_out = nullptr,
                         int timeout_ms = 10000) {
    if (binary_out != nullptr) {
        return c.call(callBody(method, std::move(params)), timeout_ms, binary_out);
    }
    return c.call(callBody(method, std::move(params)), timeout_ms);
}

struct WindowHit {
    bool found = false;
    long long id = 0;
    long long x = 0, y = 0, width = 0, height = 0;
};

// Find the fixture window in a desktop_snapshot response.
WindowHit findFixtureWindow(const Json& snap, const std::string& title) {
    WindowHit hit;
    if (!snap.contains("windows") || !snap["windows"].isArray()) return hit;
    for (const Json& w : snap["windows"].asArray()) {
        if (w.contains("title") && w["title"].isString() &&
            w["title"].asString() == title) {
            hit.found = true;
            hit.id = w.contains("id") && w["id"].isInteger() ? w["id"].asInteger() : 0;
            hit.x = w.contains("x") && w["x"].isInteger() ? w["x"].asInteger() : 0;
            hit.y = w.contains("y") && w["y"].isInteger() ? w["y"].asInteger() : 0;
            hit.width = w.contains("width") && w["width"].isInteger()
                            ? w["width"].asInteger() : 0;
            hit.height = w.contains("height") && w["height"].isInteger()
                             ? w["height"].asInteger() : 0;
            break;
        }
    }
    return hit;
}

// Take a screenshot snapshot; on success fills png + grounding and locates
// the fixture window. Returns false only on transport/protocol failure.
bool takeGroundedSnapshot(DesktopClient& c, std::vector<std::uint8_t>* png,
                          long long* capture_id, long long* revision,
                          WindowHit* win) {
    auto r = call(c, "desktop_snapshot", Json::Object{}, png, 15000);
    if (!r.isOk()) {
        std::printf("  snapshot: [%d] %s\n", static_cast<int>(r.code()),
                    r.message().c_str());
        return false;
    }
    const Json& snap = r.value();
    *capture_id = snap.contains("capture_id") ? snap["capture_id"].asInteger() : -1;
    *revision = snap.contains("revision") ? snap["revision"].asInteger() : -1;
    *win = findFixtureWindow(snap, "DD Fixture Counter");
    return true;
}

}  // namespace

int main() {
    // Mirror desktopd_main's SIGPIPE policy: every socket write goes through
    // bounded loops that check errno (server.cpp writeResponse / client.cpp
    // call). A client that times out and closes leaves the server's next
    // ::write facing EPIPE — with the default disposition that SIGPIPE would
    // kill this process mid-run (exit 141); ignored, the write simply fails
    // and the server drops the dead connection.
    signal(SIGPIPE, SIG_IGN);

    // --- Preconditions: host binaries and private displays ------------------
    const char* required[] = {"Xvfb", "i3", "xauth", "dbus-daemon"};
    for (const char* b : required) {
        if (!SessionSupervisor::binaryExists(b)) {
            std::printf("SKIP: %s not found\n", b);
            return 0;
        }
    }
    // Private displays: never :0 (host i3 — untouchable), never :95-:99
    // (capture/input/session tests own those fixed numbers). Two free numbers
    // are probed via connect(), so a stale lock cannot SKIP the gate and
    // concurrent runs cannot collide.
    const std::vector<int> frees = pickFreeDisplays(80, 94, 2);
    if (frees.size() < 2) {
        std::printf("SKIP: no two free private displays in :80-:94\n");
        return 0;
    }
    const int dispA = frees[0];  // main session
    const int dispB = frees[1];  // zero-budget Xvfb crash session

    const std::string fixture = fixturePath();
    if (::access(fixture.c_str(), X_OK) != 0) {
        std::printf("FAIL: fixture not built or not executable: %s\n",
                    fixture.c_str());
        CHECK(false);
        return ddtest::finish("integration");
    }

    const std::string scratch = ddtest::scratchDir("integration");

    // --- i3 config (i3 >= 4.22 requires the font option) --------------------
    const std::string i3config = scratch + "/i3.config";
    writeFile(i3config,
              "# integration test config\n"
              "font pango:monospace 10\n");

    // --- App catalog: the counter fixture -----------------------------------
    const std::string idfile = scratch + "/fixture_winid";
    const std::string catalog = scratch + "/applications.yaml";
    const std::string catalog_text =
        "# integration test catalog\n"
        "applications:\n"
        "  dd_fixture:\n"
        "    executable: " + fixture + "\n"
        "    enabled: true\n"
        "    args: [\"--mode\", \"counter\", \"--window-id-file\", \"" + idfile +
        "\"]\n";
    if (!writeFile(catalog, catalog_text)) {
        std::printf("FAIL: cannot write catalog %s\n", catalog.c_str());
        CHECK(false);
        return ddtest::finish("integration");
    }

    // --- Core config: session display + catalog + oversize limit ------------
    DesktopConfig config;
    config.paths.app_catalog = catalog;
    config.display.x_display = ":" + std::to_string(dispA);
    config.display.xauthority_path = scratch + "/run/Xauthority";

    // --- Supervisor A: Xvfb on dispA + i3, restart budget 1 ------------------
    SupervisorConfig scfg;
    scfg.display = dispA;
    scfg.runtime_dir = scratch + "/run";
    scfg.i3_config = i3config;
    scfg.screen = "1280x800x24";
    scfg.vnc_enabled = false;
    scfg.startup_timeout_seconds = 30;
    scfg.max_restarts = 1;

    SessionSupervisor supervisor(scfg);
    auto started = supervisor.start();
    if (!started.isOk() || supervisor.health() != HealthState::Ready) {
        std::printf("FAIL: session A did not reach READY: %s\n",
                    started.message().c_str());
        CHECK(false);
        supervisor.stop();
        return ddtest::finish("integration");
    }

    DesktopCore core(config);
    const std::string i3sock = scratch + "/run/i3.sock";
    auto opened = core.open(i3sock);
    if (!opened.isOk()) {
        std::printf("FAIL: core.open(%s): %s\n", i3sock.c_str(),
                    opened.message().c_str());
        CHECK(false);
        core.close();
        supervisor.stop();
        return ddtest::finish("integration");
    }

    // --- Server on a scratch UDS, served from a background thread -----------
    ServerConfig ncfg;
    ncfg.socket_path = scratch + "/desktop.sock";
    DesktopServer server(supervisor, ncfg);
    server.setHandler(makeToolHandler(core));
    if (!server.start().isOk()) {
        std::printf("FAIL: server.start(%s)\n", ncfg.socket_path.c_str());
        CHECK(false);
        core.close();
        supervisor.stop();
        return ddtest::finish("integration");
    }

    std::atomic<bool> stop_flag{false};
    std::thread serve([&] {
        while (!stop_flag.load()) {
            supervisor.poll();
            // FAILED: restart budget exhausted, the whole stack (Xvfb
            // included) is down — stop pumping against dead sockets.
            if (supervisor.health() != HealthState::Failed) {
                core.pumpEvents();
            }
            server.tick(50);
        }
    });

    DesktopClient client;
    if (!client.open(ncfg.socket_path).isOk()) {
        std::printf("FAIL: client.open(%s)\n", ncfg.socket_path.c_str());
        CHECK(false);
        stop_flag = true;
        serve.join();
        server.stop();
        core.close();
        supervisor.stop();
        return ddtest::finish("integration");
    }

    // =========================================================================
    // §16 happy path
    // =========================================================================

    // 1. status
    {
        auto r = call(client, "desktop_status", Json::Object{});
        CHECK(r.isOk());
    }

    // 2. launch
    {
        Json::Object p;
        p["app_id"] = Json::string("dd_fixture");
        auto r = call(client, "desktop_launch", std::move(p));
        if (!r.isOk()) {
            std::printf("  launch: [%d] %s\n", static_cast<int>(r.code()),
                        r.message().c_str());
        }
        CHECK(r.isOk());
    }

    // 3. wait for the window to appear
    {
        Json::Object p;
        p["title"] = Json::string("DD Fixture Counter");
        p["gone"] = Json::boolean(false);
        p["timeout_ms"] = Json::integer(10000);
        auto r = call(client, "desktop_wait", std::move(p));
        CHECK(r.isOk());
    }

    // 4. screenshot #1: grounding baseline + PNG sanity
    std::vector<std::uint8_t> png1;
    long long cap1 = -1, rev1 = -1;
    WindowHit win;
    {
        const bool ok = takeGroundedSnapshot(client, &png1, &cap1, &rev1, &win);
        CHECK(ok);
        CHECK(win.found);
        CHECK(png1.size() > 8 &&
              png1[0] == 0x89 && png1[1] == 'P' && png1[2] == 'N' && png1[3] == 'G');
    }

    // 5. focus
    {
        Json::Object p;
        p["window_id"] = Json::integer(win.id);
        auto r = call(client, "desktop_focus", std::move(p));
        CHECK(r.isOk());
    }

    // 6. type (counter mode ignores keys; the action must still succeed)
    {
        Json::Object p;
        p["text"] = Json::string("dd-integration");
        auto r = call(client, "desktop_type", std::move(p));
        CHECK(r.isOk());
    }

    // 7. grounded click #1 (fresh grounding)
    {
        std::vector<std::uint8_t> png_mid;
        long long cap_mid = -1, rev_mid = -1;
        WindowHit w2;
        CHECK(takeGroundedSnapshot(client, &png_mid, &cap_mid, &rev_mid, &w2));
        CHECK(w2.found);
        Json::Object p;
        p["window_id"] = Json::integer(win.id);
        p["dx"] = Json::integer(320);
        p["dy"] = Json::integer(400);
        p["capture_id"] = Json::integer(cap_mid);
        p["revision"] = Json::integer(rev_mid);
        auto r = call(client, "desktop_click", std::move(p));
        CHECK(r.isOk());
    }

    // 8. grounded click #2 + screenshot #2: the counter digit must have
    //    changed. Compare only the fixture window's counter band (window-
    //    relative x 5..80, y 215..250 — where the fixture draws the number)
    //    so a ticking i3 clock in the status bar cannot fake a difference.
    std::vector<std::uint8_t> png2;
    {
        std::vector<std::uint8_t> png_mid2;
        long long cap_mid2 = -1, rev_mid2 = -1;
        WindowHit w3;
        CHECK(takeGroundedSnapshot(client, &png_mid2, &cap_mid2, &rev_mid2, &w3));
        CHECK(w3.found);
        Json::Object p;
        p["window_id"] = Json::integer(win.id);
        p["dx"] = Json::integer(320);
        p["dy"] = Json::integer(400);
        p["capture_id"] = Json::integer(cap_mid2);
        p["revision"] = Json::integer(rev_mid2);
        auto r = call(client, "desktop_click", std::move(p));
        CHECK(r.isOk());
    }
    {
        auto r = call(client, "desktop_snapshot", Json::Object{}, &png2, 15000);
        CHECK(r.isOk());
        // Byte-size equality is not an invariant: the fixture counter changed
        // between png1 and png2 (clicks are injected), so PNG payloads differ
        // in compressed size. The real invariants are decodability and
        // identical dimensions, checked after decoding below.

        std::vector<std::uint8_t> rgba1, rgba2;
        int w1 = 0, h1 = 0, w2 = 0, h2 = 0;
        CHECK(decodePngRgba(png1, rgba1, w1, h1));
        CHECK(decodePngRgba(png2, rgba2, w2, h2));
        CHECK(w1 == w2 && h1 == h2);
        if (w1 == w2 && h1 == h2 && win.width > 0 && win.height > 0) {
            // Counter band inside the window, per fixture draw():
            // text at window-relative (20, height/2 + ascent/2).
            const int bx0 = static_cast<int>(win.x) + 5;
            const int by0 = static_cast<int>(win.y) + win.height / 2 - 30;
            const bool differs = bandDiffers(rgba1, rgba2, w1, h1,
                                             bx0, by0, bx0 + 90, by0 + 40);
            CHECK(differs);  // counter digit 0 -> 2 repainted pixels
        }
    }

    // 9. grounded scroll
    {
        std::vector<std::uint8_t> png_mid3;
        long long cap_mid3 = -1, rev_mid3 = -1;
        WindowHit w4;
        CHECK(takeGroundedSnapshot(client, &png_mid3, &cap_mid3, &rev_mid3, &w4));
        CHECK(w4.found);
        Json::Object p;
        p["window_id"] = Json::integer(win.id);
        p["clicks"] = Json::integer(3);
        p["capture_id"] = Json::integer(cap_mid3);
        p["revision"] = Json::integer(rev_mid3);
        auto r = call(client, "desktop_scroll", std::move(p));
        CHECK(r.isOk());
    }

    // =========================================================================
    // §16 failure paths
    // =========================================================================

    // 10. stale grounding: snapshot A, snapshot B (advances capture_id),
    //     then click with A's grounding -> StaleSession.
    {
        std::vector<std::uint8_t> pa, pb;
        long long capA = -1, revA = -1, capB = -1, revB = -1;
        WindowHit wa, wb;
        CHECK(takeGroundedSnapshot(client, &pa, &capA, &revA, &wa));
        CHECK(takeGroundedSnapshot(client, &pb, &capB, &revB, &wb));
        CHECK(capB > capA);  // the second snapshot advanced the counter

        Json::Object p;
        p["window_id"] = Json::integer(win.id);
        p["dx"] = Json::integer(1);
        p["dy"] = Json::integer(1);
        p["capture_id"] = Json::integer(capA);  // stale on purpose
        p["revision"] = Json::integer(revA);
        auto r = call(client, "desktop_click", std::move(p));
        CHECK(!r.isOk());
        CHECK(r.code() == ErrorCode::StaleSession);
    }

    // 11. unknown window
    {
        Json::Object p;
        p["window_id"] = Json::integer(0x7FFFFFF0);
        auto r = call(client, "desktop_focus", std::move(p));
        CHECK(!r.isOk());
        CHECK(r.code() == ErrorCode::NotFound);
    }

    // 12. oversize capture limit: a second core with a 256-byte PNG cap must
    //     reject the screenshot with ProtocolError. (Owned by this thread;
    //     the server thread never touches it.)
    {
        DesktopConfig small = config;
        small.capture.max_png_bytes = 256;
        DesktopCore small_core(small);
        CHECK(small_core.open(i3sock).isOk());
        std::vector<std::uint8_t> ignore;
        auto r = small_core.snapshot(&ignore);
        CHECK(!r.isOk());
        CHECK(r.code() == ErrorCode::ProtocolError);
        small_core.close();
    }

    // 13. serialization: the server is single-threaded, so a request that
    //     blocks for ~2s must delay an concurrent request behind it.
    {
        DesktopClient blocker;
        CHECK(blocker.open(ncfg.socket_path).isOk());
        std::atomic<int> blocker_done{0};
        std::thread t([&] {
            Json::Object p;
            p["title"] = Json::string("dd-no-such-window");
            // gone=false: the window never appears, so the wait runs the
            // full timeout and holds the single server thread (that is the
            // point of this test). gone=true would be satisfied instantly
            // because the title is absent from the tree.
            p["gone"] = Json::boolean(false);
            p["timeout_ms"] = Json::integer(2000);
            auto r = blocker.call(callBody("desktop_wait", std::move(p)), 5000);
            // The window never appears -> the wait must time out.
            CHECK(!r.isOk());
            blocker_done = 1;
        });
        sleepMs(150);  // let the blocker grab the server
        const long long t0 = nowMs();
        auto r = call(client, "desktop_status", Json::Object{}, nullptr, 8000);
        const long long elapsed = nowMs() - t0;
        CHECK(r.isOk());
        CHECK(elapsed >= 1500);  // serialized behind the 2s blocker
        t.join();
        CHECK(blocker_done.load() == 1);
        blocker.close();
    }

    // 14. close: WM_DELETE_WINDOW -> fixture exits 0, no orphans.
    {
        Json::Object p;
        p["window_id"] = Json::integer(win.id);
        auto r = call(client, "desktop_close", std::move(p));
        CHECK(r.isOk());
        ::unlink(idfile.c_str());  // belt and suspenders

        bool gone = false;
        for (int i = 0; i < 30; ++i) {
            if (!processRunning(fixture)) { gone = true; break; }
            sleepMs(200);
        }
        CHECK(gone);
        CHECK(!processRunning(fixture));
    }

    // =========================================================================
    // Crash recovery
    // =========================================================================

    // 15. i3 crash -> bounded restart -> recovery.
    {
        // pidFor can return -1 before tracking settles: guard the kill so a
        // degenerate pid can never signal our own process group (kill(0)) or
        // every child (kill(-1)).
        const int i3pid = supervisor.pidFor(ChildHandle::I3);
        CHECK(i3pid > 0);
        if (i3pid > 0) ::kill(static_cast<pid_t>(i3pid), SIGKILL);

        // The server thread's poll() drives recovery. Ready alone races the
        // pre-death stale READY, so require the restart to be visible too.
        bool recovered = false;
        for (int i = 0; i < 150; ++i) {  // up to 30s
            if (supervisor.restartCount() >= 1 &&
                supervisor.health() == HealthState::Ready) {
                recovered = true;
                break;
            }
            sleepMs(200);
        }
        CHECK(recovered);
        CHECK(supervisor.restartCount() >= 1);

        // The core's i3 connection died with the old i3; pumpEvents drops it
        // and refreshState reconnects. Status must work again.
        bool status_ok = false;
        for (int i = 0; i < 30; ++i) {
            auto r = call(client, "desktop_status", Json::Object{}, nullptr, 3000);
            if (r.isOk()) { status_ok = true; break; }
            sleepMs(500);
        }
        CHECK(status_ok);
    }

    // 16. i3 crash #2 -> restart budget exhausted -> FAILED.
    {
        const int i3pid = supervisor.pidFor(ChildHandle::I3);
        CHECK(i3pid > 0);
        if (i3pid > 0) ::kill(static_cast<pid_t>(i3pid), SIGKILL);

        bool failed = false;
        for (int i = 0; i < 50; ++i) {  // up to 10s
            if (supervisor.health() == HealthState::Failed) { failed = true; break; }
            sleepMs(200);
        }
        CHECK(failed);
        CHECK(supervisor.restartCount() == 1);  // budget was exactly 1
    }

    // 17. Xvfb crash with ZERO restart budget on a second session (dispB).
    {
        SupervisorConfig bc;
        bc.display = dispB;
        bc.runtime_dir = scratch + "/run_b";
        bc.i3_config = i3config;
        bc.screen = "800x600x24";
        bc.vnc_enabled = false;
        bc.startup_timeout_seconds = 30;
        bc.max_restarts = 0;

        SessionSupervisor supervisorB(bc);
        CHECK(supervisorB.start().isOk());
        CHECK(supervisorB.health() == HealthState::Ready);

        const int xvfbpid = supervisorB.pidFor(ChildHandle::Xvfb);
        CHECK(xvfbpid > 0);
        if (xvfbpid > 0) ::kill(static_cast<pid_t>(xvfbpid), SIGKILL);

        bool failed = false;
        for (int i = 0; i < 50; ++i) {
            // supervisorB is local to this step: the serve thread does not
            // poll it, so drive its event loop from here or the crash is
            // never detected.
            supervisorB.poll();
            if (supervisorB.health() == HealthState::Failed) { failed = true; break; }
            sleepMs(200);
        }
        CHECK(failed);
        supervisorB.stop();
        CHECK(supervisorB.childCount() == 0);
    }

    // 18. Xvfb death is graceful (regression: the daemon used to exit(1)).
    // Step 16's stopAll() killed Xvfb dispA, so the core's X connection is
    // dead while the core itself is still "open". Xlib's default I/O-error
    // handler exits on the first dead round-trip, which would take the whole
    // daemon down; the liveness guards must instead turn every X op into an
    // error and keep pumpEvents alive. If any of these exited, the binary
    // would die before the PASS line below.
    {
        core.pumpEvents();                     // must not exit(1)
        CHECK(!core.clipboardSet("x").isOk()); // dead display -> Unavailable
    }

    // =========================================================================
    // Shutdown
    // =========================================================================
    stop_flag = true;
    serve.join();
    client.close();
    server.stop();
    core.close();
    supervisor.stop();
    CHECK(supervisor.childCount() == 0);

    CHECK(!processRunning(fixture));  // nothing left behind
    // Clean Xvfb shutdown removed its socket:
    CHECK(!fileExists("/tmp/.X11-unix/X" + std::to_string(dispA)));

    return ddtest::finish("integration");
}