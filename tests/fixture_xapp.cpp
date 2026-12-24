// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

// fixture_xapp.cpp -- standalone Xlib test-application fixture for the
// ariadne-desktop integration tests (PLAN.md §16).
//
// The binary IS the test surface; no unit-test framework is needed.
// Later waves drive it as: launch -> focus -> type -> click -> counter ->
// scroll -> close -> assert no orphans.
//
// Usage:
//   ./fixture_xapp [--display D] --mode counter|echo|hang --window-id-file F
//
// Modes:
//   counter -- window "DD Fixture Counter": a large drawn integer counter;
//             every Button-1 press anywhere in the window increments and
//             redraws it. Keyboard input is ignored (must not crash).
//   echo    -- window "DD Fixture Echo": typed text (XLookupString) is
//             appended to a drawn buffer; Backspace deletes one char.
//   hang    -- window "DD Fixture Hang": ignores all input (used by
//             close-timeout tests); only structure events and the WM
//             delete-window protocol message are observed.
//
// Behaviour contract (consumed by the integration tests):
//   * After mapping, the window id (decimal) is written to --window-id-file.
//   * The process polls that file; when the file is removed, exits 0.
//   * On a WM delete/close ClientMessage (WM_DELETE_WINDOW), exits 0.
//   * SIGTERM / SIGINT -> exits 0 (tests kill orphans with SIGTERM).
//   * Focus/move/resize events are handled gracefully; unknown events never
//     abort the loop.
//
// HARD RULE: this fixture never touches the host display (:0, i3 desktop);
// the selftest runs it against a private Xvfb (:97) only.

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/keysym.h>

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include <sys/select.h>
#include <unistd.h>

namespace {

// Set by the SIGTERM/SIGINT handler; the event loop checks it every tick.
volatile sig_atomic_t g_stop = 0;

void on_term(int) { g_stop = 1; }

enum class Mode { Counter, Echo, Hang };

struct Options {
    const char* display = nullptr;      // NULL => $DISPLAY / default
    Mode mode = Mode::Counter;
    const char* window_id_file = nullptr;
};

void usage(const char* prog) {
    std::fprintf(stderr,
        "usage: %s [--display D] --mode counter|echo|hang --window-id-file F\n",
        prog);
}

bool parse_args(int argc, char** argv, Options& opt, const char* prog) {
    bool have_mode = false;
    bool have_idfile = false;
    for (int i = 1; i < argc; ++i) {
        const char* a = argv[i];
        if (std::strcmp(a, "--display") == 0) {
            if (++i >= argc) { usage(prog); return false; }
            opt.display = argv[i];
        } else if (std::strcmp(a, "--mode") == 0) {
            if (++i >= argc) { usage(prog); return false; }
            const char* v = argv[i];
            if (std::strcmp(v, "counter") == 0)      opt.mode = Mode::Counter;
            else if (std::strcmp(v, "echo") == 0)    opt.mode = Mode::Echo;
            else if (std::strcmp(v, "hang") == 0)    opt.mode = Mode::Hang;
            else { usage(prog); return false; }
            have_mode = true;
        } else if (std::strcmp(a, "--window-id-file") == 0) {
            if (++i >= argc) { usage(prog); return false; }
            opt.window_id_file = argv[i];
            have_idfile = true;
        } else {
            usage(prog);
            return false;
        }
    }
    if (!have_mode || !have_idfile) { usage(prog); return false; }
    return true;
}

// Core X fonts shipped with Xorg (Xvfb included). 'fixed' first; the rest
// are fallbacks for minimal font sets. nullptr => draw without text.
XFontStruct* load_font(Display* d) {
    static const char* const names[] = {"fixed", "9x15", "8x13", "6x13"};
    for (const char* n : names) {
        if (XFontStruct* f = XLoadQueryFont(d, n)) return f;
    }
    return nullptr;
}

class Fixture {
public:
    int run(const Options& opt);

private:
    void draw();
    void handle(XEvent& ev);
    void on_key(XKeyEvent& ev);

    Display* dpy_ = nullptr;
    Window win_ = 0;
    GC gc_ = nullptr;
    XFontStruct* font_ = nullptr;
    Atom wm_protocols_ = None;
    Atom wm_delete_ = None;
    Mode mode_ = Mode::Counter;
    const char* id_file_ = nullptr;
    int width_ = 640;
    int height_ = 480;
    long counter_ = 0;          // counter mode
    std::string echo_buf_;      // echo mode
    bool running_ = true;
};

// Draw the background and the mode-specific content (large-ish text: the
// core-font set has no scalable glyphs, so we fake size with a 3-tap bold
// pass; if no font could be loaded we at least paint the background).
void Fixture::draw() {
    const unsigned long white = WhitePixel(dpy_, DefaultScreen(dpy_));
    const unsigned long black = BlackPixel(dpy_, DefaultScreen(dpy_));
    XSetForeground(dpy_, gc_, white);
    XFillRectangle(dpy_, win_, gc_, 0, 0,
                   static_cast<unsigned>(width_),
                   static_cast<unsigned>(height_));
    XSetForeground(dpy_, gc_, black);
    if (!font_) return;

    std::string s;
    switch (mode_) {
    case Mode::Counter: s = std::to_string(counter_); break;
    case Mode::Echo:    s = echo_buf_; break;
    case Mode::Hang:    s = "HANG"; break;
    }
    if (s.empty()) return;

    XFontStruct* f = font_;
    const int y = height_ / 2 + static_cast<int>(f->max_bounds.ascent) / 2;
    const int x = 20;
    const int len = static_cast<int>(s.size());
    // Three offset taps fake a bolder/larger render with core fonts.
    XDrawString(dpy_, win_, gc_, x, y, s.c_str(), len);
    XDrawString(dpy_, win_, gc_, x + 1, y, s.c_str(), len);
    XDrawString(dpy_, win_, gc_, x, y + 1, s.c_str(), len);
    XDrawString(dpy_, win_, gc_, x + 1, y + 1, s.c_str(), len);
}

void Fixture::on_key(XKeyEvent& ev) {
    if (mode_ != Mode::Echo) return;  // other modes: keyboard is ignored
    char buf[64];
    KeySym ks = NoSymbol;
    const int n = XLookupString(&ev, buf, sizeof(buf) - 1, &ks, nullptr);
    if (ks == XK_BackSpace || (n == 1 && static_cast<unsigned char>(buf[0]) == 0x08)) {
        if (!echo_buf_.empty()) echo_buf_.pop_back();
    } else if (n > 0) {
        echo_buf_.append(buf, static_cast<size_t>(n));
        if (echo_buf_.size() > 512) {
            echo_buf_.erase(0, echo_buf_.size() - 512);  // keep buffer sane
        }
    }
    draw();
}

void Fixture::handle(XEvent& ev) {
    switch (ev.type) {
    case Expose:
        draw();
        break;
    case ConfigureNotify:
        // WM move/resize: adopt the new geometry and repaint; never abort.
        width_ = ev.xconfigure.width;
        height_ = ev.xconfigure.height;
        draw();
        break;
    case ButtonPress:
        if (mode_ == Mode::Counter && ev.xbutton.button == Button1) {
            ++counter_;
            draw();
        }
        break;
    case KeyPress:
        on_key(ev.xkey);
        break;
    case ClientMessage:
        // WM close/delete request -> clean exit 0.
        if (ev.xclient.format == 32 &&
            ev.xclient.message_type == wm_protocols_ &&
            static_cast<long>(ev.xclient.data.l[0]) == static_cast<long>(wm_delete_)) {
            running_ = false;
        }
        break;
    case FocusIn:
    case FocusOut:
        // Respond gracefully: nothing to do, just don't die.
        break;
    default:
        // Unknown events are ignored by design; the loop must never abort.
        break;
    }
}

int Fixture::run(const Options& opt) {
    mode_ = opt.mode;
    id_file_ = opt.window_id_file;

    dpy_ = XOpenDisplay(opt.display);
    if (!dpy_) {
        std::fprintf(stderr, "fixture_xapp: cannot open display '%s'\n",
                     opt.display ? opt.display : XDisplayName(nullptr));
        return 1;
    }

    const int screen = DefaultScreen(dpy_);
    win_ = XCreateSimpleWindow(dpy_, RootWindow(dpy_, screen),
                               0, 0, width_, height_, 0,
                               BlackPixel(dpy_, screen), WhitePixel(dpy_, screen));

    const char* title = "DD Fixture Counter";
    if (mode_ == Mode::Echo) title = "DD Fixture Echo";
    else if (mode_ == Mode::Hang) title = "DD Fixture Hang";
    XStoreName(dpy_, win_, title);

    wm_protocols_ = XInternAtom(dpy_, "WM_PROTOCOLS", False);
    wm_delete_ = XInternAtom(dpy_, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(dpy_, win_, &wm_delete_, 1);

    long evmask = ExposureMask | StructureNotifyMask;
    if (mode_ != Mode::Hang) {
        // 'hang' selects NO input events at all: it ignores all input.
        evmask |= ButtonPressMask | KeyPressMask | InputFocus;
    }
    XSelectInput(dpy_, win_, evmask);

    gc_ = XCreateGC(dpy_, win_, 0, nullptr);
    font_ = load_font(dpy_);

    XMapWindow(dpy_, win_);
    XFlush(dpy_);

    // Publish the window id (decimal) for the integration tests.
    std::FILE* f = std::fopen(id_file_, "w");
    if (!f) {
        std::fprintf(stderr, "fixture_xapp: cannot write window-id file '%s': %s\n",
                     id_file_, std::strerror(errno));
        return 1;
    }
    std::fprintf(f, "%lu\n", static_cast<unsigned long>(win_));
    std::fclose(f);

    // Event loop. select() with a short timeout so we keep polling:
    //  - the window-id file (removed by the test => clean exit 0), and
    //  - the SIGTERM/SIGINT stop flag.
    const int fd = ConnectionNumber(dpy_);
    while (!g_stop) {
        while (XPending(dpy_) > 0) {
            XEvent ev;
            XNextEvent(dpy_, &ev);
            handle(ev);
            if (!running_) break;
        }
        if (!running_) break;

        if (::access(id_file_, F_OK) != 0) break;  // id file removed -> exit 0

        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(fd, &rfds);
        struct timeval tv;
        tv.tv_sec = 0;
        tv.tv_usec = 100000;  // 100 ms poll granularity
        const int n = ::select(fd + 1, &rfds, nullptr, nullptr, &tv);
        if (n < 0 && errno != EINTR) {
            std::fprintf(stderr, "fixture_xapp: select failed: %s\n",
                         std::strerror(errno));
            break;
        }
    }

    XCloseDisplay(dpy_);
    return 0;  // every exit path in this fixture is a clean exit 0
}

}  // namespace

int main(int argc, char** argv) {
    Options opt;
    if (!parse_args(argc, argv, opt, argv[0])) return 2;

    struct sigaction sa;
    std::memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_term;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGTERM, &sa, nullptr);
    sigaction(SIGINT, &sa, nullptr);

    Fixture fx;
    return fx.run(opt);
}