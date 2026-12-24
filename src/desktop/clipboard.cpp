// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

// ClipboardService implementation (see clipboard.hpp, PLAN.md §7.2).
//
// Minimal X11 selection owner for UTF-8 text. One dedicated (unmapped)
// window owns CLIPBOARD + PRIMARY while a text is set; SelectionRequests for
// UTF8_STRING / TEXT targets are answered from the stored bytes, TARGETS is
// answered with the supported atom list, anything else gets a None-target
// SelectionNotify. getText() requests CLIPBOARD and pumps its own event
// queue (serving any SelectionRequest we receive, e.g. on self-transfer)
// until SelectionNotify arrives or the bounded timeout expires.

#include "desktop/clipboard.hpp"
#include "desktop/x_alive.hpp"

#include <chrono>

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <unistd.h>

namespace desktop {

namespace {

constexpr unsigned long kNow = CurrentTime;

}  // namespace

struct ClipboardService::Display {
    ::Display* xconn = nullptr;
    Window window = 0;  // owner / requestor window
    Atom clipboard = 0;
    Atom primary = 0;
    Atom utf8_string = 0;
    Atom text = 0;
    Atom targets = 0;
    Atom data_prop = 0;  // property atom handed to XConvertSelection
    std::string owned_text;
    bool owns = false;
};

ClipboardService::~ClipboardService() {
    close();
}

DesktopResult<void> ClipboardService::open(const std::string& display,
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
    Display* d = new Display;
    d->xconn = xconn;
    ::Screen* screen = DefaultScreenOfDisplay(xconn);
    Window root = RootWindowOfScreen(screen);
    d->window = ::XCreateSimpleWindow(
        xconn, root, 0, 0, 1, 1, 0,
        BlackPixelOfScreen(screen), WhitePixelOfScreen(screen));
    // SelectionRequest events are delivered to the owner window; select the
    // masks used by the canonical minimal owners (xclip/xsel).
    ::XSelectInput(xconn, d->window,
                   PropertyChangeMask | StructureNotifyMask | ExposureMask);
    d->clipboard = ::XInternAtom(xconn, "CLIPBOARD", False);
    d->primary = ::XInternAtom(xconn, "PRIMARY", False);
    d->utf8_string = ::XInternAtom(xconn, "UTF8_STRING", False);
    d->text = ::XInternAtom(xconn, "TEXT", False);
    d->targets = ::XInternAtom(xconn, "TARGETS", False);
    // Property name the owner writes the converted data to. None would leave
    // the SelectionRequest property unset (owners then cannot reply).
    d->data_prop = ::XInternAtom(xconn, "DESKTOP_CLIPBOARD_DATA", False);
    ::XFlush(xconn);
    display_ = d;
    return DesktopResult<void>::makeOk();
}

void ClipboardService::close() {
    if (display_ == nullptr) return;
    ::Display* xconn = display_->xconn;
    if (xConnAlive(xconn)) {
        if (display_->owns) {
            // Explicit cleanup: drop ownership so no client sees a stale owner.
            ::XSetSelectionOwner(xconn, display_->clipboard, None, kNow);
            ::XSetSelectionOwner(xconn, display_->primary, None, kNow);
        }
        if (display_->window != 0) {
            ::XDestroyWindow(xconn, display_->window);
        }
        ::XCloseDisplay(xconn);
    } else {
        // Server is gone: XCloseDisplay would flush into the dead socket and
        // trip the I/O-error handler (exit(1)). Drop the fd directly.
        ::close(::XConnectionNumber(xconn));
    }
    delete display_;
    display_ = nullptr;
}

namespace {

// Answer one SelectionRequest on behalf of the owner. `d` is the service's
// nested Display (defined above the member functions); kept as a template
// parameter to avoid repeating the member name noise.
template <class D>
void serveSelectionRequest(D* d, const XSelectionRequestEvent& req) {
    ::Display* xconn = d->xconn;
    Atom served = None;
    if (d->owns && (req.target == d->utf8_string || req.target == d->text)) {
        const std::string& t = d->owned_text;
        ::XChangeProperty(
            xconn, req.requestor, req.property, req.target, 8, PropModeReplace,
            reinterpret_cast<const unsigned char*>(t.data()),
            static_cast<int>(t.size()));
        served = req.target;
    } else if (req.target == d->targets) {
        Atom list[] = {d->utf8_string, d->text, d->targets};
        ::XChangeProperty(xconn, req.requestor, req.property, d->targets, 32,
                          PropModeReplace,
                          reinterpret_cast<const unsigned char*>(list),
                          static_cast<int>(sizeof(list) / sizeof(list[0])));
        served = d->targets;
    }
    // Unsupported target -> SelectionNotify with target/property None.
    XSelectionEvent ev;
    ev.type = SelectionNotify;
    ev.send_event = True;
    ev.display = xconn;
    ev.requestor = req.requestor;
    ev.selection = req.selection;
    ev.target = served;
    ev.property = req.property;
    ev.time = req.time;
    XEvent out;
    out.xselection = ev;
    ::XSendEvent(xconn, req.requestor, False, NoEventMask, &out);
    ::XFlush(xconn);
}

}  // namespace

DesktopResult<void> ClipboardService::setText(const std::string& utf8) {
    if (!isOpen()) {
        return DesktopResult<void>::makeError(ErrorCode::NotReady,
                                              "ClipboardService not open");
    }
    if (!xConnAlive(display_->xconn)) {
        return DesktopResult<void>::makeError(
            ErrorCode::Unavailable, "X connection lost: display died");
    }
    display_->owned_text = utf8;
    ::XSetSelectionOwner(display_->xconn, display_->clipboard,
                         display_->window, kNow);
    ::XSetSelectionOwner(display_->xconn, display_->primary,
                         display_->window, kNow);
    ::XFlush(display_->xconn);
    display_->owns = true;
    return DesktopResult<void>::makeOk();
}

DesktopResult<std::string> ClipboardService::getText(int timeout_ms) {
    if (!isOpen()) {
        return DesktopResult<std::string>::makeError(
            ErrorCode::NotReady, "ClipboardService not open");
    }
    if (!xConnAlive(display_->xconn)) {
        return DesktopResult<std::string>::makeError(
            ErrorCode::Unavailable, "X connection lost: display died");
    }
    ::Display* xconn = display_->xconn;
    // Xlib signature: (display, selection, target, property, requestor, time).
    ::XConvertSelection(xconn, display_->clipboard, display_->utf8_string,
                        display_->data_prop, display_->window, kNow);
    ::XSync(xconn, False);

    bool got = false;
    bool ok = false;
    std::string data;

    const auto deadline =
        std::chrono::steady_clock::now() +
        std::chrono::milliseconds(timeout_ms > 0 ? timeout_ms : 0);
    while (true) {
        while (::XPending(xconn) > 0) {
            XEvent ev;
            ::XNextEvent(xconn, &ev);
            if (ev.type == SelectionRequest) {
                // We may be requesting from ourselves (self-transfer) —
                // serve our own request so the notify can arrive.
                serveSelectionRequest(display_, ev.xselectionrequest);
                continue;
            }
            if (ev.type == SelectionNotify) {
                if (ev.xselection.requestor != display_->window) continue;
                got = true;
                if (ev.xselection.property == None) {
                    ok = false;  // owner signalled failure
                } else {
                    Atom actual_type = 0;
                    int actual_fmt = 0;
                    unsigned long nitems = 0, bytes_after = 0;
                    unsigned char* prop = nullptr;
                    int st = ::XGetWindowProperty(
                        xconn, display_->window, ev.xselection.property, 0L,
                        ~0L, False, AnyPropertyType, &actual_type, &actual_fmt,
                        &nitems, &bytes_after, &prop);
                    if (st == Success && prop != nullptr) {
                        // Whole property was returned (long_length = ~0L), so
                        // the payload size is nitems * element width.
                        unsigned long elem =
                            actual_fmt == 32 ? 4u : (actual_fmt == 16 ? 2u : 1u);
                        data.assign(reinterpret_cast<const char*>(prop),
                                    static_cast<std::size_t>(nitems * elem));
                        ok = true;
                    }
                    if (prop != nullptr) ::XFree(prop);
                }
                break;
            }
            // SelectionClear and everything else: ignore.
        }
        if (got) break;
        if (std::chrono::steady_clock::now() >= deadline) break;
        ::usleep(1000);
    }

    if (!got || !ok) {
        return DesktopResult<std::string>::makeError(
            ErrorCode::NotReady,
            got ? "selection owner refused the request"
                : "timed out waiting for SelectionNotify");
    }
    return DesktopResult<std::string>::makeOk(std::move(data));
}

void ClipboardService::pump() {
    if (!isOpen()) return;
    if (!xConnAlive(display_->xconn)) return;  // server gone: nothing to drain
    while (::XPending(display_->xconn) > 0) {
        XEvent ev;
        ::XNextEvent(display_->xconn, &ev);
        if (ev.type == SelectionRequest) {
            serveSelectionRequest(display_, ev.xselectionrequest);
        }
        // SelectionNotify/SelectionClear: nothing to do outside getText().
    }
}

}  // namespace desktop