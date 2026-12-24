// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

#pragma once
// DesktopServer — Unix-domain control socket server (PLAN.md §9).
//
// Ownership/contract:
//  - Single-threaded poll() loop; no std::mutex anywhere.
//  - Exactly one outstanding action: one client connection at a time, handled
//    to completion before the next is accepted. Concurrent connects while
//    busy are refused immediately (Busy semantics at the transport layer).
//  - Socket file mode 0600; stale socket unlinked on bind.
//  - Bounded reads/writes with a request deadline (default 10s).

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "desktop/errors.hpp"
#include "desktop/protocol.hpp"
#include "desktop/session.hpp"

namespace desktop {

struct ServerConfig {
    std::string socket_path = "/run/ariadne/desktop.sock";
    int request_timeout_ms = 10000;
};

class DesktopServer {
public:
    DesktopServer(SessionSupervisor& supervisor, ServerConfig cfg);
    ~DesktopServer();

    // Create + bind + listen + chmod 0600. Unlinks a stale socket first.
    DesktopResult<void> start();

    // Close listener and any in-flight client.
    void stop();

    // One event-loop iteration: poll the listener and the current client for
    // up to poll_ms; advance the in-flight request (bounded reads/writes,
    // deadline enforcement). Exactly one request is ever in flight.
    void tick(int poll_ms = 20);

    bool running() const { return fd_ >= 0; }

    // Install the native-tool handler (§11). Every request whose method starts
    // with "desktop_" is routed to it; the handler may attach a binary payload
    // (e.g. the screenshot) to out_frame. Other methods keep their built-in
    // handling. No handler installed -> desktop_* fails with NotReady.
    using FrameHandler = std::function<DesktopResult<Json>(const RequestEnvelope&,
                                                           WireFrame& out_frame)>;
    void setHandler(FrameHandler handler);

private:
    void acceptIfPossible();
    void handleClientReadable();
    void processFrame(const WireFrame& frame);
    bool writeResponse(const WireFrame& frame);  // true when fully written

    SessionSupervisor& supervisor_;
    ServerConfig cfg_;
    FrameHandler handler_;
    int fd_ = -1;          // listening socket
    int client_fd_ = -1;   // current (only) client, -1 when idle
    FrameReader reader_;   // resumable reassembly for the current client
    std::vector<std::uint8_t> out_buf_;  // pending response bytes
    std::size_t out_pos_ = 0;
    int64_t deadline_ms_ = 0;  // monotonic deadline for the in-flight request
};

}  // namespace desktop