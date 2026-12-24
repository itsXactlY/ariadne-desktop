// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

// capture_test — X11Capture + pure helpers (PLAN.md §6, W1.2).
//
// Pure-function tests (SHA-256 vectors, encodePng size bound, encodePng
// round-trip decoded with libpng) always run. The X11 test spawns a PRIVATE
// Xvfb (:95..:99, 640x480x24) inside the test process; it NEVER connects to
// :0 (the host desktop runs i3 there — untouchable). If Xvfb cannot be
// spawned, prints 'capture_test: SKIP (no Xvfb)' and exits 0.

#include <png.h>

#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "desktop/capture.hpp"
#include "test_common.hpp"

using namespace desktop;

namespace {

// --- known-answer vectors (FIPS 180-4) ------------------------------------

void testSha256() {
    const std::string empty =
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
    const std::string abc =
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
    const std::string abcq =
        "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1";

    CHECK_EQ(sha256Hex(reinterpret_cast<const std::uint8_t*>(""), 0), empty);
    CHECK_EQ(sha256Hex(reinterpret_cast<const std::uint8_t*>("abc"), 3), abc);
    const char* q = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    CHECK_EQ(sha256Hex(reinterpret_cast<const std::uint8_t*>(q), std::strlen(q)), abcq);
}

// --- encodePng --------------------------------------------------------------

// Encode a gradient pattern, decode the PNG with libpng, compare pixels.
void testEncodePngRoundTrip() {
    constexpr int W = 17;
    constexpr int H = 9;
    std::vector<std::uint8_t> argb(std::size_t(W) * H * 4);
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            std::uint8_t* px = &argb[(std::size_t(y) * W + x) * 4];
            px[0] = 0xffu;                          // A
            px[1] = std::uint8_t(x * 15);           // R
            px[2] = std::uint8_t(y * 28);           // G
            px[3] = std::uint8_t((x ^ y) * 7);      // B
        }
    }
    std::vector<std::uint8_t> png;
    std::string err;
    CHECK(encodePng(argb.data(), W, H, 8 << 20, png, err));
    if (!png.empty()) return;
    std::fprintf(stderr, "encodePng error: %s\n", err.c_str());

    // PNG magic.
    static const std::uint8_t magic[8] = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
    CHECK(png.size() >= 8);
    if (png.size() < 8) return;
    CHECK(std::memcmp(png.data(), magic, 8) == 0);

    // Decode with libpng: dimensions and pixels must match.
    png_image img{};
    img.version = PNG_IMAGE_VERSION;  // required by the png_image API
    CHECK(png_image_begin_read_from_memory(&img, png.data(), png.size()) != 0);
    CHECK_EQ(int(img.width), W);
    CHECK_EQ(int(img.height), H);
    CHECK(img.format == PNG_FORMAT_RGBA);
    std::vector<std::uint8_t> rgba(std::size_t(W) * H * 4);
    CHECK(png_image_finish_read(&img, nullptr, rgba.data(),
                                png_int_32(W * 4), nullptr) != 0);
    // encodePng maps ARGB [A,R,G,B] -> PNG RGBA byte order; invert locally.
    for (std::size_t i = 0; i < rgba.size(); i += 4) {
        const std::uint8_t r = rgba[i + 0], g = rgba[i + 1], b = rgba[i + 2];
        const std::uint8_t a = rgba[i + 3];
        CHECK_EQ(a, argb[i + 0]);
        CHECK_EQ(r, argb[i + 1]);
        CHECK_EQ(g, argb[i + 2]);
        CHECK_EQ(b, argb[i + 3]);
    }
}

// Oversize must fail with a ResourceExhausted-style message and never
// truncate (out stays empty).
void testEncodePngSizeBound() {
    constexpr int W = 64;
    constexpr int H = 64;
    std::vector<std::uint8_t> argb(std::size_t(W) * H * 4, 0xffu);
    std::vector<std::uint8_t> png;
    std::string err;
    CHECK(!encodePng(argb.data(), W, H, 50, png, err));
    CHECK(png.empty());  // never truncate
    CHECK(err.find("resource exhausted") != std::string::npos);

    // A generous bound always succeeds for the same input.
    CHECK(encodePng(argb.data(), W, H, 8 << 20, png, err));
    CHECK(!png.empty());
}

// --- private Xvfb X11 test ---------------------------------------------------

constexpr int kXvfbDisplayBase = 95;  // NEVER :0 — host desktop runs i3 there.

// Spawn a private Xvfb; returns child pid, or -1 if Xvfb is unavailable /
// failed to start / no free display slot.
pid_t spawnPrivateXvfb(int& display_out, std::string& display_name) {
    for (int n = kXvfbDisplayBase; n <= kXvfbDisplayBase + 4; ++n) {
        const std::string sock = "/tmp/.X11-unix/X" + std::to_string(n);
        if (::access(sock.c_str(), F_OK) == 0) continue;  // slot taken

        const pid_t pid = ::fork();
        if (pid < 0) return -1;
        if (pid == 0) {
            ::setsid();  // detach from the test process group
            const std::string disp = ":" + std::to_string(n);
            ::execlp("Xvfb", "Xvfb", disp.c_str(), "-screen", "0",
                     "640x480x24", "-nolisten", "tcp", (char*)nullptr);
            ::_exit(127);  // exec failed
        }
        // Wait for the socket to appear (bounded ~5 s).
        bool child_gone = false;
        for (int i = 0; i < 100; ++i) {
            if (::access(sock.c_str(), F_OK) == 0) {
                display_out = n;
                display_name = ":" + std::to_string(n);
                return pid;
            }
            // If the child died immediately (e.g. Xvfb missing), stop waiting.
            int st = 0;
            const pid_t reaped = ::waitpid(pid, &st, WNOHANG);
            if (reaped == pid) { child_gone = true; break; }
            ::usleep(50 * 1000);
        }
        if (!child_gone) {
            ::kill(pid, SIGKILL);
            int st = 0;
            ::waitpid(pid, &st, 0);
        }
    }
    return -1;
}

void testX11() {
    int display_num = 0;
    std::string display_name;
    const pid_t xvfb_pid = spawnPrivateXvfb(display_num, display_name);
    if (xvfb_pid < 0) {
        std::printf("capture_test: SKIP (no Xvfb)\n");
        ::exit(0);
    }

    // Retry open: the socket may appear a moment before the server accepts.
    X11Capture cap;
    DesktopResult<void> opened =
        DesktopResult<void>::makeError(ErrorCode::Unavailable, "not tried");
    for (int i = 0; i < 15 && !opened.isOk(); ++i) {
        opened = cap.open(display_name, "");  // empty xauthority: our own Xvfb
        if (!opened.isOk()) ::usleep(200 * 1000);
    }
    CHECK(opened.isOk());
    if (!opened.isOk()) {
        std::fprintf(stderr, "open failed: %s\n", opened.message().c_str());
        ::kill(xvfb_pid, SIGTERM);
        int st = 0;
        ::waitpid(xvfb_pid, &st, 0);
        return;
    }

    const std::string backend = cap.backend();
    CHECK(backend == "shm" || backend == "xgetimage");
    std::printf("note: capture backend = %s (display %s)\n",
                backend.c_str(), display_name.c_str());

    CapturedFrame first;
    auto r1 = cap.capture(1);
    CHECK(r1.isOk());
    if (r1.isOk()) {
        first = r1.value();
        CHECK_EQ(first.width, 640);
        CHECK_EQ(first.height, 480);
        CHECK_EQ(first.id, CaptureId(1));
        CHECK(first.timestamp_ms > 0);
        static const std::uint8_t magic[8] = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
        CHECK(first.png.size() >= 8);
        CHECK(std::memcmp(first.png.data(), magic, 8) == 0);
        CHECK(!first.sha256.empty());
        CHECK_EQ(first.sha256,
                 sha256Hex(first.png.data(), first.png.size()));
    }

    // Second capture of the (static, empty) screen: same pixels -> same sha.
    auto r2 = cap.capture(2);
    CHECK(r2.isOk());
    if (r2.isOk()) {
        CHECK_EQ(r2.value().width, 640);
        CHECK_EQ(r2.value().height, 480);
        CHECK_EQ(r2.value().sha256, first.sha256);
    }

    cap.close();
    CHECK(!cap.isOpen());
    CHECK(std::string(cap.backend()) == "none");

    ::kill(xvfb_pid, SIGTERM);
    int st = 0;
    ::waitpid(xvfb_pid, &st, 0);
}

}  // namespace

int main() {
    testSha256();
    testEncodePngRoundTrip();
    testEncodePngSizeBound();

    // Pure tests must pass regardless of Xvfb availability.
    if (ddtest::failureCount() > 0) {
        std::printf("capture_test: FAIL (pure-function checks)\n");
        return 1;
    }

    testX11();
    return ddtest::finish("capture_test");
}