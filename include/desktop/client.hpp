// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

#pragma once
// DesktopClient — the C++ UDS client (§9.1, §13.2).
//
// Contract:
//  - Connects to the control socket path (default
//    /run/ariadne/desktop.sock; host bind ~/.local/share/ariadne-desktop/run/
//    desktop.sock).
//  - call() -> DesktopResult<Json>: one full request/response roundtrip over
//    its own connection. The daemon serves exactly one request per connection
//    and closes it (server.cpp one-shot contract), so every call() connects,
//    sends one frame, reads one response, and closes — open() only registers
//    and validates the socket path. Not thread-safe.

#include <cstdint>
#include <string>
#include <vector>

#include "desktop/errors.hpp"
#include "desktop/json.hpp"

namespace desktop {

class DesktopClient {
public:
    DesktopClient() = default;
    ~DesktopClient();
    DesktopClient(const DesktopClient&) = delete;
    DesktopClient& operator=(const DesktopClient&) = delete;

    DesktopResult<void> open(const std::string& socket_path,
                             int timeout_ms = 5000);
    void close();
    bool isOpen() const { return fd_ >= 0; }

    // One full request/response roundtrip. `params` is the full request body
    // {method: string, params: object}; the client generates its own
    // request_id. timeout_ms bounds the whole roundtrip (send + reading one
    // response frame). Results: ok response -> makeOk(response data); error
    // response -> makeError(parsed wire code, message); transport loss ->
    // Disconnected; deadline expiry -> Timeout; framing/envelope violations
    // -> ProtocolError; malformed body -> InvalidRequest.
    DesktopResult<Json> call(const Json& body, int timeout_ms = 10000);

    // Same, plus the binary channel: when the response frame carries a
    // binary payload (§5.3 — a screenshot's PNG bytes ride the frame's
    // second stream, never the JSON envelope), it is moved into *binary_out
    // and the returned JSON stays pure metadata.
    DesktopResult<Json> call(const Json& body, int timeout_ms,
                             std::vector<std::uint8_t>* binary_out);

private:
    DesktopResult<Json> callWithBinary(const Json& params, int timeout_ms,
                                       std::vector<std::uint8_t>* binary_out);

    int fd_ = -1;
    std::string socket_path_;  // registered by open(); call() reconnects per call
};

}  // namespace desktop