// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

#pragma once
// X11Input — synthetic input via XTEST (PLAN.md §7).
//
// Contract:
//  - XTEST is REQUIRED (validated at open(); NotReady otherwise).
//  - All coordinates are ROOT-relative. Window-relative targeting is done by
//    the caller via resolveTarget() against a fresh WindowInfo.
//  - Guaranteed release: every synthetic key/button is released before the
//    call returns, including on the error path (no stuck modifiers).
//  - keyCombo takes keysym names resolvable by XStringToKeysym ("ctrl",
//    "shift", "return", "F5", "a", ...). Press order = given order, release
//    = reverse order.
//  - typeText(): printable ASCII is typed per character via XTEST keysyms
//    (deterministic, no tty side effects). Non-ASCII sets CLIPBOARD via
//    ClipboardService and dispatches the paste chord (shift+Insert).
//    ctrl+v is never sent: urxvt's tty runs IEXTEN, where ^V is lnext.
//  - Single-threaded; daemon thread only.

#include <string>
#include <vector>

#include "desktop/errors.hpp"
#include "desktop/types.hpp"

namespace desktop {

class ClipboardService;

class X11Input {
public:
    X11Input() = default;
    ~X11Input();
    X11Input(const X11Input&) = delete;
    X11Input& operator=(const X11Input&) = delete;

    // Open the X connection; validate the XTEST extension.
    DesktopResult<void> open(const std::string& display,
                             const std::string& xauthority);
    void close();
    bool isOpen() const { return display_ != nullptr; }
    bool hasXTest() const { return xtest_; }

    DesktopResult<void> move(int root_x, int root_y);
    // Button press+release. right: use button 3. double_click: two rapid
    // press/release pairs.
    DesktopResult<void> click(int root_x, int root_y, bool right = false,
                              bool double_click = false);
    // clicks > 0 = scroll down (button 5), < 0 = scroll up (button 4).
    DesktopResult<void> scroll(int root_x, int root_y, int clicks);
    // Keysym chord; empty vector is InvalidRequest.
    DesktopResult<void> keyCombo(const std::vector<std::string>& keysyms);
    // UTF-8 text via clipboard paste. clipboard must be open.
    DesktopResult<void> typeText(ClipboardService& clipboard,
                                 const std::string& utf8);

    // Resolve a window-relative offset to root coordinates, clamped into the
    // window's geometry. Pure function (testable without X).
    static Point resolveTarget(const WindowInfo& w, int dx, int dy);

private:
    struct Display;  // Xlib handles
    Display* display_ = nullptr;
    bool xtest_ = false;
};

}  // namespace desktop
