// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

// ClipboardService tests (PLAN.md §7.2). Spawns a PRIVATE Xvfb on display
// :96 and never touches :0. Skips gracefully ('clipboard_test: SKIP') when
// Xvfb is unavailable.

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <string>
#include <thread>
#include <sys/wait.h>
#include <unistd.h>

#include "desktop/clipboard.hpp"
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

void testBasics(XvfbGuard& g) {
    ClipboardService clip;
    auto r = clip.open(g.display(), "");
    CHECK(r.isOk());
    CHECK(clip.isOpen());

    // setText/getText roundtrip through a real SelectionRequest the service
    // answers itself (self-transfer).
    CHECK(clip.setText("hello clipboard").isOk());
    auto got = clip.getText(5000);
    CHECK(got.isOk());
    if (got.isOk()) CHECK_EQ(got.value(), std::string("hello clipboard"));

    // UTF-8, newlines, umlauts, em dash, tab (PLAN.md §7.2 matrix).
    const std::string utf8 = "grüße — welten!\nzweite Zeile\t§";
    CHECK(clip.setText(utf8).isOk());
    auto got2 = clip.getText(5000);
    CHECK(got2.isOk());
    if (got2.isOk()) CHECK_EQ(got2.value(), utf8);

    // Empty text still roundtrips (property set, empty payload).
    CHECK(clip.setText("").isOk());
    auto got3 = clip.getText(5000);
    CHECK(got3.isOk());
    if (got3.isOk()) CHECK_EQ(got3.value(), std::string(""));

    // Long text (16 KiB).
    const std::string long_text(16 * 1024, 'x');
    CHECK(clip.setText(long_text).isOk());
    auto got4 = clip.getText(5000);
    CHECK(got4.isOk());
    if (got4.isOk()) CHECK_EQ(got4.value(), long_text);

    // pump() with nothing pending must not crash or block.
    for (int i = 0; i < 10; ++i) clip.pump();

    clip.close();
    CHECK(!clip.isOpen());
}

void testTimeoutWhenNoOwner(XvfbGuard& g) {
    // Fresh Xvfb state: nobody owns CLIPBOARD (all prior connections are
    // gone, which releases ownership server-side).
    ClipboardService clip;
    CHECK(clip.open(g.display(), "").isOk());
    const auto t0 = std::chrono::steady_clock::now();
    auto r = clip.getText(300);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - t0).count();
    CHECK(!r.isOk());
    CHECK(r.code() == ErrorCode::NotReady);
    CHECK(r.value().empty());
    CHECK(ms < 3000);  // bounded wait, not unbounded
    clip.close();
}

void testCrossServiceSelectionRequest(XvfbGuard& g) {
    // Two independent connections: a owns CLIPBOARD, b requests it. Both
    // pumps run single-threaded per contract; the cross-connection case is
    // emulated by pumping a from a helper thread while b.getText() blocks
    // (the real daemon loop interleaves pump() calls the same way).
    ClipboardService a;
    ClipboardService b;
    CHECK(a.open(g.display(), "").isOk());
    CHECK(b.open(g.display(), "").isOk());

    CHECK(a.setText("abc").isOk());
    std::atomic<bool> stop_a{false};
    std::thread pump_a([&] {
        while (!stop_a.load()) {
            a.pump();
            ::usleep(500);
        }
    });
    auto r = b.getText(10000);
    stop_a.store(true);
    pump_a.join();
    CHECK(r.isOk());
    if (r.isOk()) CHECK_EQ(r.value(), std::string("abc"));

    // Ownership transfer: b takes over, a requests from b.
    CHECK(b.setText("xyz").isOk());
    std::atomic<bool> stop_b{false};
    std::thread pump_b([&] {
        while (!stop_b.load()) {
            b.pump();
            ::usleep(500);
        }
    });
    auto r2 = a.getText(10000);
    stop_b.store(true);
    pump_b.join();
    CHECK(r2.isOk());
    if (r2.isOk()) CHECK_EQ(r2.value(), std::string("xyz"));

    a.close();
    b.close();
}

}  // namespace

int main() {
    XvfbGuard xvfb(96);
    if (!xvfb.ok()) {
        std::printf("clipboard_test: SKIP (Xvfb unavailable)\n");
        return 0;
    }
    testBasics(xvfb);
    testTimeoutWhenNoOwner(xvfb);
    testCrossServiceSelectionRequest(xvfb);
    return ddtest::finish("clipboard_test");
}