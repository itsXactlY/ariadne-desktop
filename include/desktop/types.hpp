// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

#pragma once
// Domain value types for the native desktop subsystem (PLAN.md §4.1).
//
// Ownership/contract: plain value types, copied freely, no references to
// transport (JSON) objects. JSON is parsed only at the transport boundary.

#include <cstdint>
#include <string>
#include <vector>

namespace desktop {

using WindowId = std::uint32_t;
using WorkspaceId = std::string;
using Revision = std::uint64_t;
using CaptureId = std::uint64_t;
using ActionId = std::uint64_t;
using TaskId = std::string;

struct Point {
    int x;
    int y;
};

struct Rect {
    int x;
    int y;
    int width;
    int height;
};

struct WindowInfo {
    WindowId id = 0;
    std::string title;
    std::string app_class;
    WorkspaceId workspace;
    Rect geometry{};
    bool focused = false;
    bool floating = false;
    bool visible = false;
};

struct DesktopSnapshot {
    Revision revision = 0;
    CaptureId capture_id = 0;
    std::uint64_t timestamp_ms = 0;
    std::vector<WindowInfo> windows;
    std::string focused_window_title;
    std::string focused_workspace;
};

// Compact window state used for verification and diffing (PLAN.md §10.1):
// the transport-free shape of a DesktopSnapshot at a revision.
struct WindowSnapshot {
    Revision revision = 0;
    std::vector<WindowInfo> windows;
    std::string focused_window_title;
    std::string focused_workspace;
};

// The observed evidence for a single window (PLAN.md §10.2-10.5).
struct WindowEvidence {
    WindowId id = 0;
    std::string title;
    Rect geometry{};
    WorkspaceId workspace;
    bool visible = false;
};

}  // namespace desktop
