// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

#pragma once
// DesktopState — in-memory window/workspace state with monotonic revisions
// (PLAN.md §5.1, §10).
//
// Contract:
//  - Truth comes from i3 GET_TREE replies via applyTree(); events only
//    invalidate/trigger re-fetches. applyTree() rebuilds the table and bumps
//    the revision IFF the observable state changed (windows, focus,
//    workspaces). Identical input -> identical revision (idempotent).
//  - i3 tree rects are PARENT-RELATIVE; applyTree() must accumulate absolute
//    geometry along the node chain.
//  - Snapshot is immutable once taken; callers copy.

#include <cstdint>
#include <string>
#include <vector>

#include "desktop/errors.hpp"
#include "desktop/i3_ipc.hpp"
#include "desktop/json.hpp"
#include "desktop/types.hpp"

namespace desktop {

class DesktopState {
public:
    // Rebuild from an i3 GET_TREE reply plus the current workspace list
    // (from get_workspaces). Bumps revision only on observable change.
    // Returns NotFound if the tree payload is malformed.
    DesktopResult<void> applyTree(const Json& tree,
                                  const std::vector<std::string>& workspace_names,
                                  std::string& err);

    // Record that an event arrived (for diagnostics); does NOT change state.
    void noteEvent(const I3Event& ev);

    Revision revision() const { return revision_; }
    const std::vector<WindowInfo>& windows() const { return windows_; }
    const WindowInfo* find(WindowId id) const;
    // Unique-substring, case-insensitive title match. Returns nullptr when
    // zero or multiple windows match (ambiguity is a failure, §10).
    const WindowInfo* findByTitle(const std::string& substring) const;
    const WindowInfo* focused() const;
    std::string focusedWorkspace() const { return focused_workspace_; }
    const std::vector<std::string>& workspaces() const { return workspaces_; }

    DesktopSnapshot snapshot(CaptureId capture_id, std::uint64_t timestamp_ms) const;

    void reset();

private:
    // focused_ws_out collects the names of workspace nodes the tree marks
    // focused (each output carries exactly one; multi-output trees can have
    // several). Visibility is derived from this — i3 >= 4.16 does not emit a
    // "visible" field in GET_TREE.
    void walkNode(const Json& node, int base_x, int base_y,
                  const std::string& workspace_so_far,
                  std::vector<std::string>* focused_ws_out);

    std::vector<WindowInfo> windows_;
    std::vector<std::string> workspaces_;
    Revision revision_ = 0;
    std::string focused_workspace_;
};

}  // namespace desktop
