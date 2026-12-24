// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

// X11Input implementation (see input.hpp, PLAN.md §7.1/§7.2).
//
// All synthetic input goes through XTEST fake events. Coordinates are
// ROOT-relative; window-relative targeting is the caller's job via the pure
// resolveTarget(). Every synthetic press is released on every path — the
// press/release sequences below contain no early returns between a press and
// its matching release, and keyCombo resolves the whole chord up front so a
// bad keysym can never leave a modifier stuck down.

#include "desktop/input.hpp"

#include "desktop/clipboard.hpp"
#include "desktop/x_alive.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <utility>

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <X11/extensions/XTest.h>

namespace desktop {

namespace {

constexpr unsigned long kNow = CurrentTime;

// Resolve a chord component to a KeySym. Primary path is XStringToKeysym (the
// contract); libX11's built-in name table does not carry every colloquial
// alias ("ctrl", "shift", ...), so fall back to a small alias table and then
// to a capitalized first letter ("f5" -> "F5"). Unknown names stay unresolved
// so keyCombo can report InvalidRequest.
KeySym resolveKeysym(const std::string& name) {
    KeySym ks = ::XStringToKeysym(name.c_str());
    if (ks != NoSymbol) return ks;
    static const std::pair<const char*, const char*> kAliases[] = {
        {"ctrl", "Control_L"},       {"control", "Control_L"},
        {"lctrl", "Control_L"},      {"rctrl", "Control_R"},
        {"control_r", "Control_R"},  {"shift", "Shift_L"},
        {"lshift", "Shift_L"},       {"rshift", "Shift_R"},
        {"alt", "Alt_L"},            {"lalt", "Alt_L"},
        {"meta", "Alt_L"},           {"ralt", "Alt_R"},
        {"meta_r", "Alt_R"},         {"super", "Super_L"},
        {"win", "Super_L"},          {"cmd", "Super_L"},
        {"lsuper", "Super_L"},       {"rsuper", "Super_R"},
        {"return", "Return"},        {"enter", "Return"},
        {"esc", "Escape"},           {"del", "Delete"},
        {"pgup", "Prior"},           {"pgdn", "Next"},
        {"pgdown", "Next"},          {"tab", "Tab"},
        {"backspace", "BackSpace"},  {"bs", "BackSpace"},
        {"ins", "Insert"},           {"up", "Up"},
        {"down", "Down"},            {"left", "Left"},
        {"right", "Right"},          {"print", "Print"},
        {"printscreen", "Print"},    {"menu", "Menu"},
        {"apps", "Menu"},            {"capslock", "Caps_Lock"},
        {"numlock", "Num_Lock"},     {"scrolllock", "Scroll_Lock"},
    };
    for (const auto& alias : kAliases) {
        if (name == alias.first) {
            ks = ::XStringToKeysym(alias.second);
            if (ks != NoSymbol) return ks;
        }
    }
    if (!name.empty()) {
        std::string cap = name;
        cap[0] = static_cast<char>(
            ::toupper(static_cast<unsigned char>(cap[0])));
        if (cap != name) {
            ks = ::XStringToKeysym(cap.c_str());
            if (ks != NoSymbol) return ks;
        }
    }
    return NoSymbol;
}

// Sync so fake events are processed before the next one is injected.
void sync(::Display* xconn) {
    ::XSync(xconn, False);
}

// US-ANSI shifted key levels for printable ASCII (index = ch - 0x20):
// true when the character lives on the shifted level of its key.
constexpr bool kShiftTable[95] = {
    false, false, false, false, false, false, false, false,  // sp ! " # $ % & '
    false, false, false, false, false, false, false, false,  // ( ) * + , - . /
    false, false, false, false, false, false, false, false,  // 0..7
    false, false,                                            // 8 9
    false, false, false, false, false, false,                // : ; < = > ?
    true,                                                    // @
    true, true, true, true, true, true, true, true, true,    // A..I
    true, true, true, true, true, true, true, true,          // J..Q
    true, true, true, true, true, true, true, true, true,    // R..Z
    false, false, false, false, true,                        // [ \ ] ^ _
    true,                                                    // `
    false, false, false, false, false, false, false, false,  // a..h
    false, false, false, false, false, false, false, false,  // i..p
    false, false, false, false, false, false, false, false,  // q..x
    false, false, false,                                     // y z {
    true, false, true,                                       // | } ~
};
static_assert(sizeof(kShiftTable) == 95, "shift table covers 0x20..0x7e");

}  // namespace

struct X11Input::Display {
    ::Display* xconn = nullptr;
    int screen = 0;
};

X11Input::~X11Input() {
    close();
}

DesktopResult<void> X11Input::open(const std::string& display,
                                   const std::string& xauthority) {
    close();
    if (!xauthority.empty()) {
        ::setenv("XAUTHORITY", xauthority.c_str(), 1);
    }
    ::Display* xconn = ::XOpenDisplay(display.empty() ? nullptr : display.c_str());
    if (xconn == nullptr) {
        return DesktopResult<void>::makeError(
            ErrorCode::NotReady,
            "XOpenDisplay failed for display '" + display + "'");
    }
    int major = 0, minor = 0, event_base = 0, error_base = 0;
    if (!::XTestQueryExtension(xconn, &major, &minor, &event_base,
                               &error_base)) {
        ::XCloseDisplay(xconn);
        return DesktopResult<void>::makeError(
            ErrorCode::NotReady, "XTEST extension not available");
    }
    Display* d = new Display;
    d->xconn = xconn;
    d->screen = DefaultScreen(xconn);
    display_ = d;
    xtest_ = true;
    return DesktopResult<void>::makeOk();
}

void X11Input::close() {
    if (display_ == nullptr) return;
    if (display_->xconn != nullptr) {
        xCloseDisplayMaybeDead(display_->xconn);
    }
    delete display_;
    display_ = nullptr;
    xtest_ = false;
}

DesktopResult<void> X11Input::move(int root_x, int root_y) {
    if (!isOpen()) {
        return DesktopResult<void>::makeError(ErrorCode::NotReady,
                                              "X11Input not open");
    }
    if (!xConnAlive(display_->xconn)) {
        return DesktopResult<void>::makeError(
            ErrorCode::Unavailable, "X connection lost: display died");
    }
    ::XTestFakeMotionEvent(display_->xconn, display_->screen, root_x, root_y,
                           kNow);
    sync(display_->xconn);
    return DesktopResult<void>::makeOk();
}

DesktopResult<void> X11Input::click(int root_x, int root_y, bool right,
                                    bool double_click) {
    if (!isOpen()) {
        return DesktopResult<void>::makeError(ErrorCode::NotReady,
                                              "X11Input not open");
    }
    if (!xConnAlive(display_->xconn)) {
        return DesktopResult<void>::makeError(
            ErrorCode::Unavailable, "X connection lost: display died");
    }
    // Move first (best effort — if the motion fails the connection is broken
    // anyway and the releases below still execute).
    (void)move(root_x, root_y);
    const unsigned int button = right ? 3u : 1u;
    const int pairs = double_click ? 2 : 1;
    for (int i = 0; i < pairs; ++i) {
        // No early return between press and release: guaranteed release.
        ::XTestFakeButtonEvent(display_->xconn, button, True, kNow);
        sync(display_->xconn);
        ::XTestFakeButtonEvent(display_->xconn, button, False, kNow);
        sync(display_->xconn);
    }
    return DesktopResult<void>::makeOk();
}

DesktopResult<void> X11Input::scroll(int root_x, int root_y, int clicks) {
    if (!isOpen()) {
        return DesktopResult<void>::makeError(ErrorCode::NotReady,
                                              "X11Input not open");
    }
    if (!xConnAlive(display_->xconn)) {
        return DesktopResult<void>::makeError(
            ErrorCode::Unavailable, "X connection lost: display died");
    }
    if (clicks == 0) {
        return DesktopResult<void>::makeError(ErrorCode::InvalidRequest,
                                              "scroll clicks == 0");
    }
    (void)move(root_x, root_y);
    const unsigned int button = clicks > 0 ? 5u : 4u;
    long n = clicks > 0 ? clicks : -static_cast<long>(clicks);  // INT_MIN-safe
    for (long i = 0; i < n; ++i) {
        ::XTestFakeButtonEvent(display_->xconn, button, True, kNow);
        sync(display_->xconn);
        ::XTestFakeButtonEvent(display_->xconn, button, False, kNow);
        sync(display_->xconn);
    }
    return DesktopResult<void>::makeOk();
}

DesktopResult<void> X11Input::keyCombo(const std::vector<std::string>& keysyms) {
    if (!isOpen()) {
        return DesktopResult<void>::makeError(ErrorCode::NotReady,
                                              "X11Input not open");
    }
    if (!xConnAlive(display_->xconn)) {
        return DesktopResult<void>::makeError(
            ErrorCode::Unavailable, "X connection lost: display died");
    }
    if (keysyms.empty()) {
        return DesktopResult<void>::makeError(ErrorCode::InvalidRequest,
                                              "empty key chord");
    }
    // Resolve the entire chord BEFORE pressing anything so a bad name can
    // never leave a key down.
    std::vector<KeySym> syms;
    syms.reserve(keysyms.size());
    for (const std::string& name : keysyms) {
        KeySym ks = resolveKeysym(name);
        if (ks == NoSymbol) {
            return DesktopResult<void>::makeError(
                ErrorCode::InvalidRequest,
                "unresolvable keysym name: '" + name + "'");
        }
        syms.push_back(ks);
    }
    // Press in the given order...
    for (KeySym ks : syms) {
        KeyCode kc = ::XKeysymToKeycode(display_->xconn, ks);
        ::XTestFakeKeyEvent(display_->xconn, kc, True, kNow);
        sync(display_->xconn);
    }
    // ...release in reverse order (no early exit between press and release).
    for (std::size_t i = syms.size(); i-- > 0;) {
        KeyCode kc = ::XKeysymToKeycode(display_->xconn, syms[i]);
        ::XTestFakeKeyEvent(display_->xconn, kc, False, kNow);
        sync(display_->xconn);
    }
    return DesktopResult<void>::makeOk();
}

DesktopResult<void> X11Input::typeText(ClipboardService& clipboard,
                                       const std::string& utf8) {
    if (utf8.empty()) {
        return DesktopResult<void>::makeOk();
    }
    // Printable ASCII goes per character through XTEST keysyms: in the X11
    // latin1 range (0x20..0x7e) the KeySym IS the ASCII code. Deterministic
    // and tty-clean — the old clipboard+ctrl+v path is actively wrong for
    // terminals: urxvt's tty runs IEXTEN, so ^V is the line discipline's
    // lnext ("quote next character") and every type() armed a stray
    // literal-next that corrupted later input.
    const bool ascii =
        std::all_of(utf8.begin(), utf8.end(), [](unsigned char c) {
            return c >= 0x20 && c < 0x7f;
        });
    if (ascii) {
        if (!isOpen()) {
            return DesktopResult<void>::makeError(ErrorCode::NotReady,
                                                  "X11Input not open");
        }
        if (!xConnAlive(display_->xconn)) {
            return DesktopResult<void>::makeError(
                ErrorCode::Unavailable, "X connection lost: display died");
        }
        const KeyCode shiftKc =
            ::XKeysymToKeycode(display_->xconn, resolveKeysym("shift"));
        for (const unsigned char c : utf8) {
            const KeyCode kc =
                ::XKeysymToKeycode(display_->xconn, static_cast<KeySym>(c));
            if (kc == 0) continue;  // unrepresentable on this layout
            if (kShiftTable[c - 0x20]) {
                // Shift down, tap the key, release — always in that order,
                // so a tap can never escape the modifier (guaranteed release).
                ::XTestFakeKeyEvent(display_->xconn, shiftKc, True, kNow);
                sync(display_->xconn);
                ::XTestFakeKeyEvent(display_->xconn, kc, True, kNow);
                ::XTestFakeKeyEvent(display_->xconn, kc, False, kNow);
                ::XTestFakeKeyEvent(display_->xconn, shiftKc, False, kNow);
            } else {
                ::XTestFakeKeyEvent(display_->xconn, kc, True, kNow);
                sync(display_->xconn);
                ::XTestFakeKeyEvent(display_->xconn, kc, False, kNow);
            }
            sync(display_->xconn);
        }
        return DesktopResult<void>::makeOk();
    }
    // Non-ASCII: clipboard + paste chord. shift+Insert pastes CLIPBOARD in
    // urxvt with no tty side effects.
    auto set = clipboard.setText(utf8);
    if (!set.isOk()) {
        return DesktopResult<void>::makeError(set.code(), set.message());
    }
    return keyCombo({"shift", "insert"});
}

Point X11Input::resolveTarget(const WindowInfo& w, int dx, int dy) {
    const Rect& g = w.geometry;
    int x = g.x + dx;
    int y = g.y + dy;
    // Clamp into the window geometry; a degenerate (zero-sized) window pins
    // to its origin.
    if (g.width > 0) {
        const int lo = g.x;
        const int hi = g.x + g.width - 1;
        x = std::min(x, hi);
        x = std::max(x, lo);
    } else {
        x = g.x;
    }
    if (g.height > 0) {
        const int lo = g.y;
        const int hi = g.y + g.height - 1;
        y = std::min(y, hi);
        y = std::max(y, lo);
    } else {
        y = g.y;
    }
    return Point{x, y};
}

}  // namespace desktop