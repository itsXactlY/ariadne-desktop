// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

#pragma once
// I3IpcClient — native i3 IPC framing + client (PLAN.md §5).
//
// Wire format (i3-ipc, little-endian):
//   6-byte magic "i3-ipc" | uint32 payload_length | uint32 message_type | payload
//
// Message types (verified empirically against i3 4.25.1 on 2026-12-18;
// matches i3 src/ipc.h):
//    0 COMMAND            req <raw command string>  reply [{"success":bool,...}]
//    1 GET_WORKSPACES     req []                    reply [workspace,...]
//    2 SUBSCRIBE          req ["window",...]        reply {"success":true}
//    3 GET_OUTPUTS        req []                    reply [output,...]
//    4 GET_TREE           req {}                    reply tree object
//    5 GET_MARKS          req []                    reply []
//    6 GET_BAR_CONFIG     req {}                    reply bar config
//    7 GET_VERSION        req {}                    reply version object
//    8 GET_BINDING_MODES  9 GET_CONFIG  10 SEND_TICKET  11 SYNC
// Replies echo the request type (no high bit set). i3 has NO UNSUBSCRIBE and
// NO PING/PONG: a subscription ends only when the socket is closed.
// Event wire types: 0=workspace, 1=output, 2=mode, 3=window, 4=barconfig.
//
// Ownership/contract:
//  - Single-threaded; used from the daemon poll loop only. No std::mutex.
//  - connect() is deadline-bounded; all reads/writes bounded.
//  - pump() is NON-BLOCKING: drains whatever arrived, parses frames, returns
//    collected events. Connection loss (EOF/parse error) -> connected()==false;
//    the caller must reconnect() and re-SUBSCRIBE (subscriptions do not
//    survive reconnect; the client never silently duplicates them).
//  - subscribe() sends a type-2 request and consumes i3's {"success":true}
//    reply. There is no UNSUBSCRIBE: to stop the event stream, disconnect().
//  - While subscribed, the socket carries an event stream: use pump() only.
//    Synchronous command()/getTree()/getWorkspaces()/version() are for the
//    pre-subscribe phase.

#include <cstdint>
#include <string>
#include <vector>

#include "desktop/errors.hpp"
#include "desktop/json.hpp"

namespace desktop {

// First four bytes of the 6-byte "i3-ipc" magic, read as LE32. The wire
// always carries the full literal; this constant exists for reference only.
constexpr std::uint32_t kI3Magic = 0x692d3369u;
constexpr std::size_t kMaxI3PayloadBytes = 8u << 20;

enum class I3MsgType : std::uint32_t {
    Command = 0,
    GetWorkspaces = 1,   // request []                    -> [workspace,...]
    Subscribe = 2,       // request ["window",...]        -> {"success":true}
    GetOutputs = 3,
    GetTree = 4,         // request {}                    -> tree object
    GetMarks = 5,
    GetBarConfig = 6,
    GetVersion = 7,      // request {}                    -> version object
    GetBindingModes = 8,
    GetConfig = 9,
    SendTicket = 10,
    Sync = 11,
};

enum class I3EventType : std::uint32_t {
    Workspace = 0,
    Output = 1,
    Mode = 2,
    Window = 3,
    Barconfig = 4,
};

struct I3Frame {
    std::uint32_t type = 0;
    std::string payload;
};

// Encode one i3-ipc frame (magic + length + type + payload).
std::vector<std::uint8_t> encodeI3Frame(std::uint32_t type, const std::string& payload);

// Resumable frame reassembler for the i3 stream. Oversized length fields are
// rejected before allocation (sticky failure).
class I3FrameReader {
public:
    bool feed(const std::uint8_t* data, std::size_t n);
    // Try to extract the next frame. On true, out is filled and consumed
    // bytes discarded. Sticky false-once-failed semantics via failed().
    bool nextFrame(I3Frame& out, std::string& err);
    bool failed() const { return failed_; }
    std::size_t buffered() const { return buf_.size(); }

private:
    std::vector<std::uint8_t> buf_;
    bool failed_ = false;
};

// One parsed event from a subscription stream.
struct I3Event {
    I3EventType type = I3EventType::Window;
    int change = 0;  // event-type-specific (e.g. window: 0 close, 1 new)
    Json payload = Json::object(Json::Object{});
};

// Parse an event frame payload (wire type + JSON payload) into I3Event.
bool parseI3Event(std::uint32_t wire_type, const std::string& payload,
                  I3Event& out, std::string& err);

class I3IpcClient {
public:
    I3IpcClient() = default;
    ~I3IpcClient();
    I3IpcClient(const I3IpcClient&) = delete;
    I3IpcClient& operator=(const I3IpcClient&) = delete;

    // Connect to the i3 IPC socket (typically /run/ariadne/i3.sock).
    // Bounded by timeout_ms. Returns NotReady on connect failure.
    DesktopResult<void> connect(const std::string& socket_path, int timeout_ms);
    void disconnect();
    bool connected() const { return fd_ >= 0; }
    bool subscribed() const { return subscribed_; }

    // Non-blocking pump: read whatever is available, parse frames, append
    // events to out. Returns false when the connection was lost (caller must
    // reconnect + resubscribe). poll_ms<=0 is a pure drain.
    bool pump(std::vector<I3Event>& out, int poll_ms = 0);

    // Pre-subscribe synchronous round trips (deadline-bounded).
    // command() sends a type-0 COMMAND request whose payload is the RAW
    // command string in i3 config syntax (verified against i3 4.25.1:
    // src/ipc.c run_command feeds the payload bytes verbatim into
    // parse_command(); a JSON object is a parse error). To target a window,
    // prefix with criteria, e.g. [id="0x600001"] focus. i3 replies with a
    // one-element array [{"success":bool,...}]; success=false is surfaced as
    // ErrorCode::CommandFailed carrying i3's error text.
    DesktopResult<Json> command(const std::string& raw_command, int timeout_ms);
    // GET_TREE (type 4): full tree of workspaces/containers/windows.
    DesktopResult<Json> getTree(int timeout_ms);
    // GET_WORKSPACES (type 1): array of workspace objects.
    DesktopResult<Json> getWorkspaces(int timeout_ms);
    // GET_VERSION (type 7): liveness probe + version info.
    DesktopResult<Json> version(int timeout_ms);

    // Subscribe to event types (type 2). i3 replies {"success":true} (or
    // {"success":false,"error":...}); the reply is consumed here. There is no
    // UNSUBSCRIBE in i3: to stop the stream, disconnect() (clears the flag).
    // After a successful subscribe, only pump() may read the socket;
    // subscriptions are replayed by the caller after reconnect.
    DesktopResult<void> subscribe(const std::vector<I3EventType>& types,
                                  int timeout_ms);

private:
    bool sendFrame(std::uint32_t type, const std::string& payload, int timeout_ms);
    // Read exactly one frame (deadline-bounded), parse JSON payload.
    DesktopResult<Json> readReply(int timeout_ms);

    int fd_ = -1;
    I3FrameReader reader_;
    bool subscribed_ = false;
};

}  // namespace desktop
