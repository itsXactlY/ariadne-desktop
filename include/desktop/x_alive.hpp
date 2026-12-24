// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

#pragma once
// x_alive.hpp — liveness probe for X connections that may have died with
// their server.
//
// Xlib's default I/O-error handler calls exit(1). In a supervised session the
// X server can die underneath a running client (Xvfb crash, session FAILED,
// display restart), and the next X round-trip on the dead connection would
// take the whole daemon down with it. Before any X operation we probe the
// connection socket with a non-blocking MSG_PEEK: a pending EOF means the
// server is gone, pending protocol data means it is alive. MSG_PEEK consumes
// nothing, so the probe is safe to run beside the normal Xlib read path.
//
// This covers every deterministic death. A server that dies in the window
// between a successful probe and the operation itself still trips the default
// handler; that race is vanishingly rare and no cheaper to close without a
// per-call longjmp guard.

#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <X11/Xlib.h>

namespace desktop {

// True when the X server is still on the other end of `dpy`.
inline bool xConnAlive(::Display* dpy) {
    if (dpy == nullptr) return false;
    const int fd = ::XConnectionNumber(dpy);
    if (fd < 0) return false;
    struct pollfd pfd;
    pfd.fd = fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    // Nothing pending: no queued EOF, assume alive (the next probe catches it).
    if (::poll(&pfd, 1, 0) != 1) return true;
    char b;
    const ssize_t r = ::recv(fd, &b, 1, MSG_PEEK);
    return r > 0;  // 0 = EOF (server gone); <0 = connection error
}

// Close a display connection that may be dead. XCloseDisplay on a dead
// connection flushes into the socket, the write fails, and Xlib invokes the
// I/O-error handler — exit(1) at the worst possible moment (shutdown). A dead
// connection is dropped at the fd level instead; a live one closes normally.
inline void xCloseDisplayMaybeDead(::Display* dpy) {
    if (dpy == nullptr) return;
    if (xConnAlive(dpy)) {
        ::XCloseDisplay(dpy);
    } else {
        ::close(::XConnectionNumber(dpy));
    }
}

}  // namespace desktop
