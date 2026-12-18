#pragma once
// DesktopClient — the C++ UDS client (§9.1, §13.2).
//
// Contract:
//  - Connects to the control socket path (default
//    /run/ariadne/desktop.sock; host bind ~/.local/share/ariadne-desktop/run/
//    desktop.sock).
//  - send(Json) -> Json with the full request/response roundtrip; raises
//    DesktopError on protocol/transport failure.
//  - One connection at a time; not thread-safe (daemon is single-threaded
//    per connection anyway).

#include <string>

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
    DesktopResult<Json> call(const Json& params, int timeout_ms = 5000);

private:
    int fd_ = -1;
};

}  // namespace desktop
