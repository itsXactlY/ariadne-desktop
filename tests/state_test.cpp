// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

// DesktopState tests (PLAN.md §5.1, §10): tree parsing with parent-relative
// rect accumulation, revision idempotency, findByTitle ambiguity rules and
// snapshot construction. No X11, no i3 — pure in-memory trees.

#include <string>
#include <vector>

#include "desktop/state.hpp"
#include "test_common.hpp"

using namespace desktop;

namespace {

// A representative GET_TREE reply:
//   root
//    ├── con "1: main"  (rect 0,0 1920x1080)
//    │    ├── con "split" (rect 100,50 800x600)
//    │    │    └── window 12345 "Firefox Docs" (rect 5,5 640x480, focused)
//    │    │        -> absolute (105,55 640x480)
//    │    └── floating_nodes: window 222 "Terminal" (rect 10,20 300x200,
//    │        floating="user_on") -> absolute (110,70 300x200)
//    └── workspace "2: web" (rect 0,0 1280x1024)
//         ├── window 333 "Web" (not on the focused workspace)
//         └── window 444 "Firefox Backup" (for ambiguity tests)
//
// Fixture mirrors the real i3 >= 4.16 tree schema: there is NO "visible"
// field anywhere; visibility is derived from the workspace node marked
// focused (ws1 carries focused=true).
Json makeTree() {
    Json win12345 = Json::object(Json::Object{});
    win12345["type"] = Json::string("x");
    win12345["window"] = Json::integer(12345);
    Json props1 = Json::object(Json::Object{});
    props1["class"] = Json::string("firefox");
    props1["title"] = Json::string("Firefox Docs");
    win12345["window_properties"] = props1;
    win12345["name"] = Json::string("Firefox Docs");
    Json r1 = Json::object(Json::Object{});
    r1["x"] = Json::integer(5);
    r1["y"] = Json::integer(5);
    r1["width"] = Json::integer(640);
    r1["height"] = Json::integer(480);
    win12345["rect"] = r1;
    win12345["focused"] = Json::boolean(true);

    Json win222 = Json::object(Json::Object{});
    win222["type"] = Json::string("x");
    win222["window"] = Json::integer(222);
    Json props2 = Json::object(Json::Object{});
    props2["class"] = Json::string("xterm");
    props2["title"] = Json::string("Terminal");
    win222["window_properties"] = props2;
    Json r2 = Json::object(Json::Object{});
    r2["x"] = Json::integer(10);
    r2["y"] = Json::integer(20);
    r2["width"] = Json::integer(300);
    r2["height"] = Json::integer(200);
    win222["rect"] = r2;
    win222["focused"] = Json::boolean(false);
    win222["floating"] = Json::string("user_on");  // i3: enum string, not bool

    Json split = Json::object(Json::Object{});
    split["type"] = Json::string("con");
    Json rs = Json::object(Json::Object{});
    rs["x"] = Json::integer(100);
    rs["y"] = Json::integer(50);
    rs["width"] = Json::integer(800);
    rs["height"] = Json::integer(600);
    split["rect"] = rs;
    Json::Array split_nodes;
    split_nodes.push_back(win12345);
    split["nodes"] = Json::array(split_nodes);
    Json::Array floating;
    floating.push_back(win222);
    split["floating_nodes"] = Json::array(floating);

    Json ws1 = Json::object(Json::Object{});
    ws1["type"] = Json::string("workspace");
    ws1["name"] = Json::string("1: main");
    ws1["focused"] = Json::boolean(true);
    Json rw1 = Json::object(Json::Object{});
    rw1["x"] = Json::integer(0);
    rw1["y"] = Json::integer(0);
    rw1["width"] = Json::integer(1920);
    rw1["height"] = Json::integer(1080);
    ws1["rect"] = rw1;
    Json::Array ws1_nodes;
    ws1_nodes.push_back(split);
    ws1["nodes"] = Json::array(ws1_nodes);

    auto makeWindow = [](std::int64_t id, const char* cls, const char* title,
                         const char* /*unused*/) {
        Json w = Json::object(Json::Object{});
        w["type"] = Json::string("x");
        w["window"] = Json::integer(id);
        Json props = Json::object(Json::Object{});
        props["class"] = Json::string(cls);
        props["title"] = Json::string(title);
        w["window_properties"] = props;
        Json r = Json::object(Json::Object{});
        r["x"] = Json::integer(0);
        r["y"] = Json::integer(0);
        r["width"] = Json::integer(100);
        r["height"] = Json::integer(100);
        w["rect"] = r;
        w["focused"] = Json::boolean(false);
        return w;
    };

    Json win333 = makeWindow(333, "firefox", "Web", nullptr);
    Json win444 = makeWindow(444, "firefox", "Firefox Backup", nullptr);

    Json ws2 = Json::object(Json::Object{});
    ws2["type"] = Json::string("workspace");
    ws2["name"] = Json::string("2: web");
    Json rw2 = Json::object(Json::Object{});
    rw2["x"] = Json::integer(0);
    rw2["y"] = Json::integer(0);
    rw2["width"] = Json::integer(1280);
    rw2["height"] = Json::integer(1024);
    ws2["rect"] = rw2;
    Json::Array ws2_nodes;
    ws2_nodes.push_back(win333);
    ws2_nodes.push_back(win444);
    ws2["nodes"] = Json::array(ws2_nodes);

    Json root = Json::object(Json::Object{});
    root["type"] = Json::string("root");
    Json::Array roots;
    roots.push_back(ws1);
    roots.push_back(ws2);
    root["nodes"] = Json::array(roots);
    return root;
}

const std::vector<std::string> kWorkspaces = {"1: main", "2: web"};

}  // namespace

int main() {
    // --- Malformed tree ----------------------------------------------------
    {
        DesktopState st;
        std::string err;
        auto r = st.applyTree(Json::integer(5), kWorkspaces, err);
        CHECK(!r.isOk());
        CHECK(r.code() == ErrorCode::NotFound);
        CHECK(!err.empty());
        CHECK_EQ(st.revision(), 0u);
    }

    DesktopState st;
    std::string err;

    // --- Valid tree: parsing, absolute geometry, focus, workspace ----------
    {
        auto r = st.applyTree(makeTree(), kWorkspaces, err);
        CHECK(r.isOk());
        CHECK_EQ(st.revision(), 1u);  // first observation bumps to 1
        CHECK_EQ(st.windows().size(), 4u);
        CHECK_EQ(st.workspaces().size(), 2u);
        CHECK(st.workspaces()[0] == "1: main");
        CHECK(st.focusedWorkspace() == "1: main");

        const WindowInfo* w = st.find(12345);
        CHECK(w != nullptr);
        if (w) {
            // 100 + 5 = 105, 50 + 5 = 55 (parent-relative accumulation).
            CHECK_EQ(w->geometry.x, 105);
            CHECK_EQ(w->geometry.y, 55);
            CHECK_EQ(w->geometry.width, 640);
            CHECK_EQ(w->geometry.height, 480);
            CHECK(w->title == "Firefox Docs");
            CHECK(w->app_class == "firefox");
            CHECK(w->workspace == "1: main");
            CHECK(w->focused);
            CHECK(w->visible);
        }

        const WindowInfo* fl = st.find(222);
        CHECK(fl != nullptr);
        if (fl) {
            // Inside split's floating_nodes: base (100,50) + (10,20).
            CHECK_EQ(fl->geometry.x, 110);
            CHECK_EQ(fl->geometry.y, 70);
            CHECK(fl->title == "Terminal");
            CHECK(!fl->focused);
            CHECK(fl->floating);
        }

        const WindowInfo* hid = st.find(333);
        CHECK(hid != nullptr);
        if (hid) {
            CHECK(!hid->visible);
            CHECK(hid->workspace == "2: web");
        }

        CHECK(st.find(999999) == nullptr);
        CHECK(st.focused() != nullptr);
        if (st.focused()) CHECK_EQ(st.focused()->id, 12345u);
    }

    // --- Idempotency: identical input -> identical revision ----------------
    {
        const Revision rev = st.revision();
        CHECK(st.applyTree(makeTree(), kWorkspaces, err).isOk());
        CHECK_EQ(st.revision(), rev);
        CHECK(st.applyTree(makeTree(), kWorkspaces, err).isOk());
        CHECK_EQ(st.revision(), rev);
    }

    // --- Observable change bumps the revision ------------------------------
    {
        const Revision rev = st.revision();
        Json changed = makeTree();
        // Move window 12345: its parent-relative x becomes 6 (abs 106).
        changed["nodes"][0]["nodes"][0]["nodes"][0]["rect"]["x"] =
            Json::integer(6);
        CHECK(st.applyTree(changed, kWorkspaces, err).isOk());
        CHECK_EQ(st.revision(), rev + 1);
        const WindowInfo* w = st.find(12345);
        CHECK(w != nullptr);
        if (w) CHECK_EQ(w->geometry.x, 106);

        // Identical again -> no bump.
        CHECK(st.applyTree(changed, kWorkspaces, err).isOk());
        CHECK_EQ(st.revision(), rev + 1);

        // Workspace-list-only change is observable too.
        CHECK(st.applyTree(changed, {"1: main"}, err).isOk());
        CHECK_EQ(st.revision(), rev + 2);
        CHECK(st.applyTree(changed, {"1: main"}, err).isOk());
        CHECK_EQ(st.revision(), rev + 2);

        // Focus move is observable.
        Json refocused = changed;
        refocused["nodes"][0]["nodes"][0]["nodes"][0]["focused"] =
            Json::boolean(false);
        refocused["nodes"][1]["nodes"][0]["focused"] = Json::boolean(true);
        // Workspace focus follows the window focus (real trees mark exactly
        // one workspace per output focused).
        refocused["nodes"][0]["focused"] = Json::boolean(false);
        refocused["nodes"][1]["focused"] = Json::boolean(true);
        CHECK(st.applyTree(refocused, {"1: main"}, err).isOk());
        CHECK_EQ(st.revision(), rev + 3);
        CHECK(st.focusedWorkspace() == "2: web");
    }

    // --- findByTitle: unique case-insensitive substring --------------------
    {
        CHECK(st.findByTitle("FIREFOX DOCS") != nullptr);
        CHECK(st.findByTitle("firefox docs") != nullptr);
        CHECK(st.findByTitle("Docs") != nullptr);
        if (st.findByTitle("docs")) {
            CHECK_EQ(st.findByTitle("docs")->id, 12345u);
        }
        // Ambiguity: two titles contain "firefox" -> nullptr (§10).
        CHECK(st.findByTitle("firefox") == nullptr);
        CHECK(st.findByTitle("FIREFOX") == nullptr);
        // No match -> nullptr.
        CHECK(st.findByTitle("zzz-no-such-window") == nullptr);
        CHECK(st.findByTitle("Terminal ") == nullptr);
        CHECK(st.findByTitle("term") != nullptr);
    }

    // --- snapshot() ---------------------------------------------------------
    {
        const DesktopSnapshot snap = st.snapshot(77, 123456789ull);
        CHECK_EQ(snap.revision, st.revision());
        CHECK_EQ(snap.capture_id, 77u);
        CHECK_EQ(snap.timestamp_ms, 123456789ull);
        CHECK_EQ(snap.windows.size(), st.windows().size());
        CHECK(snap.focused_workspace == "2: web");
        // focused_window_title follows the current focus.
        if (const WindowInfo* f = st.focused()) {
            CHECK(snap.focused_window_title == f->title);
        }
    }

    // --- reset() -------------------------------------------------------------
    {
        st.reset();
        CHECK_EQ(st.revision(), 0u);
        CHECK_EQ(st.windows().size(), 0u);
        CHECK(st.find(12345) == nullptr);
        CHECK(st.findByTitle("docs") == nullptr);
        CHECK(st.focused() == nullptr);
        CHECK(st.focusedWorkspace().empty());
        CHECK_EQ(st.workspaces().size(), 0u);
        // Re-applying the same tree after reset bumps from 0 again.
        CHECK(st.applyTree(makeTree(), kWorkspaces, err).isOk());
        CHECK_EQ(st.revision(), 1u);
    }

    // --- floating placement: i3 enum strings, not booleans ------------------
    {
        // i3 >= 4.22 reports "floating" as auto_off|auto_on|user_on|user_off.
        // The inventory must map exactly {auto_on, user_on} to floating and
        // {auto_off, user_off} to tiled (floatingField() in state.cpp).
        auto win = [](std::int64_t id, const char* fl) {
            Json w = Json::object(Json::Object{});
            w["type"] = Json::string("con");
            w["window"] = Json::integer(id);
            Json props = Json::object(Json::Object{});
            props["class"] = Json::string("urxvt");
            props["title"] = Json::string("win");
            w["window_properties"] = props;
            Json r = Json::object(Json::Object{});
            r["x"] = Json::integer(0);
            r["y"] = Json::integer(0);
            r["width"] = Json::integer(100);
            r["height"] = Json::integer(100);
            w["rect"] = r;
            w["focused"] = Json::boolean(false);
            w["floating"] = Json::string(fl);
            return w;
        };
        Json ws = Json::object(Json::Object{});
        ws["type"] = Json::string("workspace");
        ws["name"] = Json::string("1: main");
        ws["focused"] = Json::boolean(true);
        Json rw = Json::object(Json::Object{});
        rw["x"] = Json::integer(0);
        rw["y"] = Json::integer(0);
        rw["width"] = Json::integer(1600);
        rw["height"] = Json::integer(900);
        ws["rect"] = rw;
        Json::Array tiled;
        tiled.push_back(win(1, "auto_off"));
        ws["nodes"] = Json::array(tiled);
        Json::Array floated;
        floated.push_back(win(2, "user_on"));
        floated.push_back(win(3, "auto_on"));
        floated.push_back(win(4, "user_off"));
        ws["floating_nodes"] = Json::array(floated);
        Json root = Json::object(Json::Object{});
        root["type"] = Json::string("root");
        Json::Array roots;
        roots.push_back(ws);
        root["nodes"] = Json::array(roots);

        DesktopState st2;
        std::string err2;
        CHECK(st2.applyTree(root, {"1: main"}, err2).isOk());
        const WindowInfo* w1 = st2.find(1);
        const WindowInfo* w2 = st2.find(2);
        const WindowInfo* w3 = st2.find(3);
        const WindowInfo* w4 = st2.find(4);
        CHECK(w1 && w2 && w3 && w4);
        if (w1) CHECK(!w1->floating);  // auto_off: tiled
        if (w2) CHECK(w2->floating);   // user_on: floated by user
        if (w3) CHECK(w3->floating);   // auto_on: floated by constraints
        if (w4) CHECK(!w4->floating);  // user_off: pinned back into tiling
    }

    return ddtest::finish("state");
}