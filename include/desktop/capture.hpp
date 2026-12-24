// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

#pragma once
// X11Capture — full-desktop screenshot via Xlib (PLAN.md §6).
//
// Contract:
//  - Backend: MIT-SHM (XShmGetImage) when the extension is present, plain
//    XGetImage otherwise. Both validated at open(); the chosen backend is
//    reported. Never falls back silently mid-session.
//  - Output is always a complete PNG <= max_bytes. Oversize is an ERROR
//    (ResourceExhausted-style message), never silent truncation (§9.1).
//  - Every frame gets a caller-supplied CaptureId, timestamp, dimensions and
//    sha256 (hex) of the PNG bytes (§6.2, §10).
//  - Single-threaded; open/close from the daemon thread only.

#include <cstdint>
#include <string>
#include <vector>

#include "desktop/errors.hpp"
#include "desktop/types.hpp"

namespace desktop {

struct CaptureSettings {
    int max_bytes = 8 << 20;   // hard PNG size bound (§9.1)
    bool prefer_shm = true;    // MIT-SHM when available
};

struct CapturedFrame {
    CaptureId id = 0;
    std::uint64_t timestamp_ms = 0;
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> png;  // encoded PNG, never truncated
    std::string sha256;             // hex digest of png bytes
};

// Pure helpers (no X connection; unit-testable anywhere):
//  - encodePng: ARGB rows (top-down, 4 bytes/px, X11 z-priority ordering
//    handled by the caller — pass premultiplied-agnostic raw ARGB) -> PNG.
//    Returns false + err when encoded size would exceed max_bytes.
//  - sha256Hex: native SHA-256, no external crypto dependency.
bool encodePng(const std::uint8_t* argb_rows, int width, int height,
               int max_bytes, std::vector<std::uint8_t>& out, std::string& err);
std::string sha256Hex(const std::uint8_t* data, std::size_t n);

class X11Capture {
public:
    X11Capture() = default;
    ~X11Capture();
    X11Capture(const X11Capture&) = delete;
    X11Capture& operator=(const X11Capture&) = delete;

    // Open the X connection (display like ":0", xauthority path). Validates
    // MIT-SHM presence when prefer_shm; records the active backend.
    DesktopResult<void> open(const std::string& display,
                             const std::string& xauthority,
                             const CaptureSettings& settings = {});
    void close();
    bool isOpen() const { return display_ != nullptr; }
    const char* backend() const { return backend_; }

    // Capture the full root window. `id` is assigned by the caller (the core
    // owns the CaptureId counter). NotReady when closed.
    DesktopResult<CapturedFrame> capture(CaptureId id);

private:
    struct Display;  // Xlib handles (XDisplay*, window, visuals)
    Display* display_ = nullptr;
    const char* backend_ = "none";
    CaptureSettings settings_;
    bool has_shm_ = false;
};

}  // namespace desktop
