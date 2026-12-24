// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

// microbench — bounded-operation microbenchmarks for docs/desktop/BENCHMARKS.md.
//
// Standalone: no pod, no i3. Exercises the same library code paths the daemon
// uses (protocol framing, envelope codec, DesktopState::applyTree, clipboard
// selection) on this host. Clipboard runs against a PRIVATE Xvfb (display
// :97, 640x480) following the clipboard_test convention — host :0 is never
// touched (GUARDRAILS G1).
//
// Build (same flags as mk/desktop.mk):
//   g++ -std=c++20 -Wall -Wextra -Werror -O2 -pipe -Iinclude
//       benchmarks/microbench.cpp <all DESKTOP_SRC from mk/desktop.mk>
//       -lX11 -lXext -lXtst -lpng -o build/dd_microbench
//
// Reports mean per-op latency; numbers go into BENCHMARKS.md verbatim.
// Not part of `make test`.

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdint>
#include <string>
#include <vector>
#include <sys/wait.h>
#include <unistd.h>

#include "desktop/clipboard.hpp"
#include "desktop/protocol.hpp"
#include "desktop/state.hpp"

using namespace desktop;
using clk = std::chrono::steady_clock;

namespace {

template <class F>
double meanNs(int n, F&& fn) {
    fn();  // warm-up
    auto t0 = clk::now();
    for (int i = 0; i < n; ++i) fn();
    auto t1 = clk::now();
    return std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0)
               .count() / static_cast<double>(n);
}

double toUs(double ns) { return ns / 1000.0; }
double mibPerSec(double mib, double ns) { return mib * 1e9 / ns; }

volatile std::uint64_t g_sink = 0;  // defeat dead-code elimination

std::uint64_t hashStr(const std::string& s) {
    std::uint64_t h = 1469598103934665603ull;
    for (char c : s) {
        h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ull;
    }
    return h;
}

// Representative small request as the tool layer emits it (method names per
// src/desktop/tool_handler.cpp): desktop_click with a window_id.
std::string smallRequestJson() {
    return R"({"protocol_version":1,"request_id":"c0ffee42-0001","method":")"
           R"(desktop_click","params":{"window_id":12345,"x":640,"y":360}})";
}

// A large-but-legal request: desktop_type carrying a ~1 MiB text payload
// (the protocol allows up to kMaxMetadataBytes = 1 MiB of control JSON).
std::string largeRequestJson() {
    const std::size_t text_len = 1000 * 1024;  // just under the 1 MiB limit
    std::string out =
        R"({"protocol_version":1,"request_id":"c0ffee42-0002","method":")"
        R"(desktop_type","params":{"text":")";
    out.reserve(text_len + 128);
    for (std::size_t i = 0; i < text_len; ++i) {
        out += 'a' + static_cast<char>(i % 26);
    }
    out += R"("}})";
    return out;
}

// ---- B1/B2: frame encode+decode ---------------------------------------------

void benchFrameRoundtrip() {
    // Small request envelope as metadata, no binary.
    const std::string meta = smallRequestJson();
    {
        WireFrame wf;
        wf.metadata = meta;
        auto bytes = encodeFrame(wf);
        const int n = 200000;
        double ns = meanNs(n, [&] {
            WireFrame in;
            std::string err;
            FrameReader r;
            r.feed(bytes.data(), bytes.size());
            FrameStatus s = r.nextFrame(in, err);
            g_sink += hashStr(in.metadata) + (s == FrameStatus::Ok ? 1 : 0);
        });
        std::printf("B1 frame roundtrip, %zu B metadata: %8.3f us/op, %7.0f kops/s\n",
                    bytes.size(), toUs(ns), 1e6 / ns);
    }

    // Near-limit metadata (1 MiB JSON envelope).
    {
        const std::string big = largeRequestJson();
        WireFrame wf;
        wf.metadata = big;
        auto bytes = encodeFrame(wf);
        const int n = 3000;
        double ns = meanNs(n, [&] {
            WireFrame in;
            std::string err;
            FrameReader r;
            r.feed(bytes.data(), bytes.size());
            FrameStatus s = r.nextFrame(in, err);
            g_sink += hashStr(in.metadata) + (s == FrameStatus::Ok ? 1 : 0);
        });
        const double mib = static_cast<double>(bytes.size()) / (1024.0 * 1024.0);
        std::printf("B2 frame roundtrip, %zu B metadata: %8.2f us/op, %6.1f MiB/s\n",
                    bytes.size(), toUs(ns), mibPerSec(mib, ns));
    }

    // 8 MiB binary attachment (screenshot-class payload), small metadata.
    {
        WireFrame wf;
        wf.metadata = smallRequestJson();
        wf.binary.assign(8u << 20, 0xAB);
        auto bytes = encodeFrame(wf);
        const int n = 2000;
        double ns = meanNs(n, [&] {
            WireFrame in;
            std::string err;
            FrameReader r;
            r.feed(bytes.data(), bytes.size());
            FrameStatus s = r.nextFrame(in, err);
            g_sink += in.binary.size() + (s == FrameStatus::Ok ? 1 : 0);
        });
        const double mib = static_cast<double>(bytes.size()) / (1024.0 * 1024.0);
        std::printf("B3 frame roundtrip, 8 MiB binary: %8.2f us/op, %6.1f MiB/s\n",
                    toUs(ns), mibPerSec(mib, ns));
    }
}

// ---- B4: envelope codec (parseRequest / encodeResponse) ----------------------

void benchEnvelopeCodec() {
    const std::string meta = smallRequestJson();
    {
        const int n = 200000;
        double ns = meanNs(n, [&] {
            RequestEnvelope req;
            std::string err;
            bool ok = parseRequest(meta, req, err);
            g_sink += ok ? 1 : 0;
        });
        std::printf("B4 parseRequest (desktop_click, %zu B): %8.2f us/op\n",
                    meta.size(), toUs(ns));
    }
    {
        ResponseEnvelope resp;
        resp.request_id = "c0ffee42-0001";
        resp.ok = true;
        resp.revision = 184;
        Json::Object data;
        data["windows"] = Json::integer(7);
        resp.data = Json::object(std::move(data));
        const std::string wire = encodeResponse(resp);
        const int n = 200000;
        double ns = meanNs(n, [&] {
            std::string out = encodeResponse(resp);
            g_sink += hashStr(out);
        });
        std::printf("B5 encodeResponse (%zu B out): %8.2f us/op\n",
                    wire.size(), toUs(ns));
    }
    {
        const std::string big = largeRequestJson();
        const int n = 3000;
        double ns = meanNs(n, [&] {
            RequestEnvelope req;
            std::string err;
            bool ok = parseRequest(big, req, err);
            g_sink += ok ? 1 : 0;
        });
        const double mib = static_cast<double>(big.size()) / (1024.0 * 1024.0);
        std::printf("B6 parseRequest (~1 MiB desktop_type): %8.2f us/op, %6.1f MiB/s\n",
                    toUs(ns), mibPerSec(mib, ns));
    }
}

// ---- B7/B8: DesktopState::applyTree ------------------------------------------

// A GET_TREE-style tree with `count` windows under one focused workspace,
// mirroring the schema in tests/state_test.cpp (i3 >= 4.16, parent-relative
// rects, no "visible" field).
Json makeTree(int count) {
    Json root = Json::object(Json::Object{});
    root["type"] = Json::string("root");

    Json ws = Json::object(Json::Object{});
    ws["type"] = Json::string("workspace");
    ws["name"] = Json::string("1: main");
    ws["focused"] = Json::boolean(true);
    Json r = Json::object(Json::Object{});
    r["x"] = Json::integer(0);
    r["y"] = Json::integer(0);
    r["width"] = Json::integer(1920);
    r["height"] = Json::integer(1080);
    ws["rect"] = r;

    Json::Array nodes;
    for (int i = 0; i < count; ++i) {
        Json w = Json::object(Json::Object{});
        w["type"] = Json::string("x");
        w["window"] = Json::integer(1000 + i);
        Json props = Json::object(Json::Object{});
        props["class"] = Json::string("xterm");
        props["title"] = Json::string("Terminal " + std::to_string(i));
        w["window_properties"] = props;
        Json wr = Json::object(Json::Object{});
        wr["x"] = Json::integer(10 + i);
        wr["y"] = Json::integer(20 + i);
        wr["width"] = Json::integer(640);
        wr["height"] = Json::integer(480);
        w["rect"] = wr;
        w["focused"] = Json::boolean(i == 0);
        nodes.push_back(w);
    }
    ws["nodes"] = Json::array(std::move(nodes));

    Json::Array roots;
    roots.push_back(ws);
    root["nodes"] = Json::array(std::move(roots));
    return root;
}

void benchState() {
    for (int count : {1, 10, 50}) {
        Json tree = makeTree(count);
        const std::vector<std::string> wsnames = {"1: main"};
        DesktopState st;
        std::string err;
        // Warm-up + correctness: first apply bumps revision to 1.
        st.applyTree(tree, wsnames, err);
        const auto rev_first = st.revision();
        (void)rev_first;

        const int n = 200000 / count;
        double ns = meanNs(n, [&] {
            DesktopState s;
            std::string e;
            s.applyTree(tree, wsnames, e);
            g_sink += s.windows().size();
        });
        // Idempotent re-apply (identical tree -> no revision bump): the
        // daemon pays this cost on every refresh when nothing changed.
        double ns_idem = meanNs(n, [&] {
            st.applyTree(tree, wsnames, err);
            g_sink += st.windows().size();
        });
        std::printf("B7 applyTree, %2d windows (fresh state):  %8.2f us/op\n",
                    count, toUs(ns));
        std::printf("B8 applyTree, %2d windows (idempotent):   %8.2f us/op\n",
                    count, toUs(ns_idem));
    }
}

// ---- B9/B10: clipboard set/get via private Xvfb --------------------------------

// Spawns "Xvfb :97 -screen 0 640x480x24" (private, like clipboard_test's
// :96 guard); kills only the PID we spawned.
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

void benchClipboard() {
    XvfbGuard g(97);
    if (!g.ok()) {
        std::printf("B9/B10 clipboard: SKIP (private Xvfb unavailable)\n");
        return;
    }
    ClipboardService clip;
    auto r = clip.open(g.display(), "");
    if (!r.isOk()) {
        std::printf("B9/B10 clipboard: SKIP (open failed)\n");
        return;
    }

    {
        const std::string text(64, 'k');
        const int n = 20000;
        double ns = meanNs(n, [&] {
            auto s = clip.setText(text);
            g_sink += s.isOk() ? 1 : 0;
        });
        std::printf("B9  clipboard setText (64 B):   %8.2f us/op\n", toUs(ns));
    }
    {
        const std::string text(16 * 1024, 'x');
        const int n = 2000;
        double ns = meanNs(n, [&] {
            auto s = clip.setText(text);
            g_sink += s.isOk() ? 1 : 0;
        });
        std::printf("B10 clipboard setText (16 KiB): %8.2f us/op\n", toUs(ns));
    }
    {
        const std::string text(64, 'k');
        clip.setText(text);
        const int n = 20000;
        double ns = meanNs(n, [&] {
            auto got = clip.getText(5000);  // self-transfer roundtrip
            g_sink += got.isOk() ? got.value().size() : 0;
        });
        std::printf("B11 clipboard getText roundtrip (64 B): %8.2f us/op\n",
                    toUs(ns));
    }
    clip.close();
}

}  // namespace

int main() {
    std::printf("== ariadne-desktop microbench ==\n");
    benchFrameRoundtrip();
    benchEnvelopeCodec();
    benchState();
    benchClipboard();
    std::printf("(sink=%llu)\n", static_cast<unsigned long long>(g_sink));
    return 0;
}
