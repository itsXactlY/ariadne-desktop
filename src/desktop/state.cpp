// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

// DesktopState — in-memory window/workspace state with monotonic revisions
// (PLAN.md §5.1, §10). Truth comes from i3 GET_TREE replies; rects in the
// tree are parent-relative and are accumulated into absolute geometry here.

#include "desktop/state.hpp"

#include <cctype>
#include <algorithm>
#include <string>
#include <utility>

namespace desktop {

namespace {

bool sameRect(const Rect& a, const Rect& b) {
    return a.x == b.x && a.y == b.y && a.width == b.width &&
           a.height == b.height;
}

bool sameWindow(const WindowInfo& a, const WindowInfo& b) {
    return a.id == b.id && a.title == b.title && a.app_class == b.app_class &&
           a.workspace == b.workspace && sameRect(a.geometry, b.geometry) &&
           a.focused == b.focused && a.floating == b.floating &&
           a.visible == b.visible;
}

bool sameWindowVector(const std::vector<WindowInfo>& a,
                      const std::vector<WindowInfo>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (!sameWindow(a[i], b[i])) return false;
    }
    return true;
}

std::string asciiLower(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        c = static_cast<char>(
            std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

const Json* objField(const Json& node, const char* key) {
    if (!node.isObject()) return nullptr;
    const Json::Object& o = node.asObject();
    const auto it = o.find(key);
    return it == o.end() ? nullptr : &it->second;
}

std::string stringField(const Json& node, const char* key) {
    const Json* v = objField(node, key);
    if (v && v->isString()) return v->asString();
    return {};
}

bool boolField(const Json& node, const char* key) {
    const Json* v = objField(node, key);
    return v && v->isBool() && v->asBool();
}

// i3's tree does not use a boolean for floating: the field is the enum
// string "auto_off" | "auto_on" | "user_on" | "user_off" (i3 >= 4.22).
// boolField() would silently read every window as tiled, so the inventory
// could never report a floated window. Floating iff the con ends up in the
// floating placement: "user_on" (user floated it) or "auto_on" (constraints
// or window type forced it). "user_off" pins a formerly-floated con back
// into the tiling tree and must read as tiled.
bool floatingField(const Json& node, const char* key) {
    const Json* v = objField(node, key);
    if (!v || !v->isString()) return false;
    const std::string s = v->asString();
    return s == "auto_on" || s == "user_on";
}

int intField(const Json& node, const char* key, int fallback = 0) {
    const Json* v = objField(node, key);
    if (v && v->isNumber()) return static_cast<int>(v->asNumber());
    return fallback;
}

// Accumulate absolute geometry: node["rect"] is relative to the parent.
void rectAbsolute(const Json& node, int base_x, int base_y, Rect& out) {
    const Json* r = objField(node, "rect");
    if (!r || !r->isObject()) {
        out.x = base_x;
        out.y = base_y;
        out.width = 0;
        out.height = 0;
        return;
    }
    out.x = base_x + intField(*r, "x");
    out.y = base_y + intField(*r, "y");
    out.width = intField(*r, "width");
    out.height = intField(*r, "height");
}

}  // namespace

void DesktopState::walkNode(const Json& node, int base_x, int base_y,
                            const std::string& workspace_so_far,
                            std::vector<std::string>* focused_ws_out) {
    if (!node.isObject()) return;

    std::string workspace = workspace_so_far;
    const std::string node_type = stringField(node, "type");
    if (node_type == "workspace") {
        const std::string name = stringField(node, "name");
        if (!name.empty()) workspace = name;
        // i3 marks the currently displayed workspace of an output focused.
        if (focused_ws_out && !name.empty() && boolField(node, "focused")) {
            focused_ws_out->push_back(name);
        }
    }

    // Window node: identified by the _NET_WM window property.
    const Json* window_id = objField(node, "window");
    if (window_id && window_id->isNumber()) {
        WindowInfo info;
        info.id = static_cast<WindowId>(window_id->asInteger());
        const Json* props = objField(node, "window_properties");
        std::string title;
        std::string app_class;
        if (props && props->isObject()) {
            if (const Json* title_j = objField(*props, "title");
                title_j && title_j->isString()) {
                title = title_j->asString();
            }
            if (const Json* class_j = objField(*props, "class");
                class_j && class_j->isString()) {
                app_class = class_j->asString();
            }
        }
        if (title.empty()) title = stringField(node, "name");
        info.title = std::move(title);
        info.app_class = std::move(app_class);
        info.workspace = workspace;
        info.focused = boolField(node, "focused");
        // i3 >= 4.16 has no "visible" field in the tree; visibility is
        // resolved in applyTree() from the focused workspace(s).
        info.visible = false;
        // Window nodes carry their own "floating" placement (i3 tree schema:
        // enum string, not boolean — see floatingField()).
        info.floating = floatingField(node, "floating");
        rectAbsolute(node, base_x, base_y, info.geometry);
        windows_.push_back(std::move(info));
        // Window leaves have no children to recurse into.
        return;
    }

    // Container node: accumulate its rect and recurse into children.
    int child_x = base_x;
    int child_y = base_y;
    Rect r {};
    if (node.contains("rect")) {
        rectAbsolute(node, base_x, base_y, r);
        child_x = r.x;
        child_y = r.y;
    }

    if (const Json* children = objField(node, "nodes");
        children && children->isArray()) {
        for (const Json& child : children->asArray()) {
            walkNode(child, child_x, child_y, workspace, focused_ws_out);
        }
    }
    if (const Json* floating = objField(node, "floating_nodes");
        floating && floating->isArray()) {
        for (const Json& child : floating->asArray()) {
            walkNode(child, child_x, child_y, workspace, focused_ws_out);
        }
    }
}

DesktopResult<void> DesktopState::applyTree(
    const Json& tree, const std::vector<std::string>& workspace_names,
    std::string& err) {
    if (!tree.isObject()) {
        err = "GET_TREE payload is not a JSON object";
        return DesktopResult<void>::makeError(ErrorCode::NotFound, err);
    }

    std::vector<WindowInfo> previous;
    windows_.swap(previous);  // walk into windows_; keep old table for the diff
    std::vector<std::string> focused_ws_candidates;
    if (const Json* nodes = objField(tree, "nodes"); nodes && nodes->isArray()) {
        for (const Json& child : nodes->asArray()) {
            // Root-level containers are outputs; walkNode picks up the
            // workspace names below them.
            std::string ws = stringField(child, "name");
            walkNode(child, 0, 0, ws, &focused_ws_candidates);
        }
    } else {
        // No nodes: degenerate but structurally valid tree.
        walkNode(tree, 0, 0, std::string(), &focused_ws_candidates);
    }

    std::string fresh_focus_ws;
    for (const WindowInfo& w : windows_) {
        if (w.focused) {
            fresh_focus_ws = w.workspace;
            break;
        }
    }

    // Visibility derivation: a window is visible iff it lives in a workspace
    // the tree marks focused. When no workspace node declares focus (empty
    // trees, synthetic fixtures), fall back to the focused window's
    // workspace.
    if (focused_ws_candidates.empty() && !fresh_focus_ws.empty()) {
        focused_ws_candidates.push_back(fresh_focus_ws);
    }
    for (WindowInfo& w : windows_) {
        w.visible = std::find(focused_ws_candidates.begin(),
                              focused_ws_candidates.end(),
                              w.workspace) != focused_ws_candidates.end();
    }

    // windows_ now holds the new table; previous holds the old one.
    const bool changed = !sameWindowVector(windows_, previous) ||
                         workspaces_ != workspace_names ||
                         focused_workspace_ != fresh_focus_ws;

    workspaces_ = workspace_names;
    focused_workspace_ = std::move(fresh_focus_ws);
    if (changed) ++revision_;
    return DesktopResult<void>::makeOk();
}

void DesktopState::noteEvent(const I3Event& ev) {
    // Diagnostics only: events never mutate observable state directly
    // (state.hpp contract). Nothing to record with the fixed members.
    (void)ev;
}

const WindowInfo* DesktopState::find(WindowId id) const {
    for (const WindowInfo& w : windows_) {
        if (w.id == id) return &w;
    }
    return nullptr;
}

const WindowInfo* DesktopState::findByTitle(
    const std::string& substring) const {
    const std::string needle = asciiLower(substring);
    const WindowInfo* hit = nullptr;
    for (const WindowInfo& w : windows_) {
        if (asciiLower(w.title).find(needle) != std::string::npos) {
            if (hit) return nullptr;  // ambiguous -> failure (§10)
            hit = &w;
        }
    }
    return hit;
}

const WindowInfo* DesktopState::focused() const {
    for (const WindowInfo& w : windows_) {
        if (w.focused) return &w;
    }
    return nullptr;
}

DesktopSnapshot DesktopState::snapshot(CaptureId capture_id,
                                       std::uint64_t timestamp_ms) const {
    DesktopSnapshot snap;
    snap.revision = revision_;
    snap.capture_id = capture_id;
    snap.timestamp_ms = timestamp_ms;
    snap.windows = windows_;
    if (const WindowInfo* f = focused()) snap.focused_window_title = f->title;
    snap.focused_workspace = focused_workspace_;
    return snap;
}

void DesktopState::reset() {
    windows_.clear();
    workspaces_.clear();
    focused_workspace_.clear();
    revision_ = 0;
}

}  // namespace desktop