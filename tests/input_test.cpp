// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

// X11Input tests (PLAN.md §7). resolveTarget is pure and always runs; the
// X-dependent part spawns a PRIVATE Xvfb on display :96 and never touches
// :0. Skips gracefully ('input_test: SKIP') when Xvfb is unavailable.

#include <csignal>
#include <cstdio>
#include <string>
#include <sys/wait.h>
#include <unistd.h>

#include "desktop/clipboard.hpp"
#include "desktop/input.hpp"
#include "test_common.hpp"

using namespace desktop;

namespace {

// Spawns "Xvfb :N -screen 0 640x480x24", waits for the socket, kills on
// destruction. Never touches the user's :0.
class XvfbGuard {
public:
    explicit XvfbGuard(int display_number) {
        display_arg_ = ":" + std::to_string(display_number);
        pid_t pid = ::fork();
        if (pid < 0) return;
        if (pid == 0) {
            ::execlp("Xvfb", "Xvfb", display_arg_.c_str(), "-screen", "0",
                     "640x480x24", static_cast<char*>(nullptr));
            ::_exit(127);
        }
        pid_ = pid;
        const std::string sock =
            "/tmp/.X11-unix/X" + std::to_string(display_number);
        for (int i = 0; i < 150; ++i) {  // up to ~3 s
            ::usleep(20000);
            int status = 0;
            if (::waitpid(pid_, &status, WNOHANG) == pid_) return;  // died
            if (::access(sock.c_str(), F_OK) == 0) {
                ready_ = true;
                return;
            }
        }
    }
    ~XvfbGuard() {
        if (pid_ > 0) {
            ::kill(pid_, SIGTERM);
            int status = 0;
            ::waitpid(pid_, &status, 0);
        }
    }
    XvfbGuard(const XvfbGuard&) = delete;
    XvfbGuard& operator=(const XvfbGuard&) = delete;
    bool ok() const { return ready_; }
    const std::string& display() const { return display_arg_; }

private:
    pid_t pid_ = -1;
    bool ready_ = false;
    std::string display_arg_;
};

void testResolveTargetPure() {
    // Always runs — no X needed.
    WindowInfo w;
    w.geometry = Rect{100, 50, 200, 100};

    // Inside the window: origin + offset.
    Point p = X11Input::resolveTarget(w, 0, 0);
    CHECK_EQ(p.x, 100);
    CHECK_EQ(p.y, 50);
    p = X11Input::resolveTarget(w, 50, 60);
    CHECK_EQ(p.x, 150);
    CHECK_EQ(p.y, 110);

    // Negative offsets clamp back to the origin (both axes).
    p = X11Input::resolveTarget(w, -10, -20);
    CHECK_EQ(p.x, 100);
    CHECK_EQ(p.y, 50);

    // Offsets beyond the far edge clamp to the last pixel (both axes).
    p = X11Input::resolveTarget(w, 500, 500);
    CHECK_EQ(p.x, 299);
    CHECK_EQ(p.y, 149);

    // Mixed: x beyond, y negative.
    p = X11Input::resolveTarget(w, 1000, -5);
    CHECK_EQ(p.x, 299);
    CHECK_EQ(p.y, 50);

    // Degenerate (zero-sized) window pins to its origin.
    WindowInfo zw;
    zw.geometry = Rect{10, 10, 0, 0};
    p = X11Input::resolveTarget(zw, 5, 5);
    CHECK_EQ(p.x, 10);
    CHECK_EQ(p.y, 10);
    p = X11Input::resolveTarget(zw, -5, -5);
    CHECK_EQ(p.x, 10);
    CHECK_EQ(p.y, 10);
}

void testX11InputAgainstXvfb(XvfbGuard& g) {
    X11Input input;
    auto r = input.open(g.display(), "");
    CHECK(r.isOk());
    CHECK(input.isOpen());
    CHECK(input.hasXTest());

    // Synthetic input: motion, buttons, scroll, chords — must not crash and
    // must report success (guaranteed release on every path).
    CHECK(input.move(320, 240).isOk());
    CHECK(input.click(100, 100).isOk());
    CHECK((input.click(100, 100, true, true).isOk()));
    CHECK(input.scroll(100, 100, 3).isOk());
    CHECK(input.scroll(100, 100, -2).isOk());
    CHECK((input.keyCombo({"ctrl", "v"}).isOk()));
    CHECK((input.keyCombo({"ctrl", "shift", "s"}).isOk()));

    // Invalid chords are rejected BEFORE any key goes down.
    auto empty = input.keyCombo({});
    CHECK(!empty.isOk());
    CHECK(empty.code() == ErrorCode::InvalidRequest);
    auto bad = input.keyCombo({"ctrl", "not_a_keysym"});
    CHECK(!bad.isOk());
    CHECK(bad.code() == ErrorCode::InvalidRequest);

    // Opening against a dead display fails cleanly with NotReady.
    X11Input dead;
    auto dr = dead.open(":99998", "");
    CHECK(!dr.isOk());
    CHECK(dr.code() == ErrorCode::NotReady);
    CHECK(!dead.isOpen());

    // Clipboard roundtrip on the same Xvfb (SelectionRequest-driven flow),
    // then typeText = setText + ctrl+v paste chord.
    ClipboardService clip;
    CHECK(clip.open(g.display(), "").isOk());
    CHECK(clip.setText("hello paste").isOk());
    auto got = clip.getText(5000);
    CHECK(got.isOk());
    if (got.isOk()) CHECK_EQ(got.value(), std::string("hello paste"));
    CHECK(input.typeText(clip, "hello").isOk());
    clip.close();

    input.close();
    CHECK(!input.isOpen());
}

}  // namespace

int main() {
    testResolveTargetPure();

    XvfbGuard xvfb(96);
    if (!xvfb.ok()) {
        std::printf("input_test: SKIP (Xvfb unavailable)\n");
        return 0;
    }
    testX11InputAgainstXvfb(xvfb);
    return ddtest::finish("input_test");
}