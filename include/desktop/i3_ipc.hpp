#pragma once
// I3IpcClient — native i3 IPC framing + client (PLAN.md §5).
//
// Wire format (i3-ipc, little-endian):
//   uint32 magic 0x69332d69 | uint32 payload_length | uint32 message_type | payload
// Message types: 0=command, 1=get_value, 2=subscribe, 3=unsubscribe, 4=ping,
// 5=pong. Event wire types: 0=workspace, 1=output, 2=mode, 3=window,
// 4=barconfig. Payloads are JSON (except pong: JSON with version fields).
//
// Ownership/contract:
//  - Single-threaded; used from the daemon poll loop only. No std::mutex.
//  - connect() is deadline-bounded; all reads/writes bounded.
//  - pump() is NON-BLOCKING: drains whatever arrived, parses frames, returns
//    collected events. Connection loss (EOF/parse error) -> connected()==false;
//    the caller must reconnect() and re-SUBSCRIBE (subscriptions do not
//    survive reconnect; the client never silently duplicates them).
//  - While subscribed, the socket carries an event stream: use pump() only.
//    Synchronous command()/getValue()/ping() are for the pre-subscribe phase.

#include <cstdint>
#include <string>
#include <vector>

#include "desktop/errors.hpp"
#include "desktop/json.hpp"

namespace desktop {

constexpr std::uint32_t kI3Magic = 0x69332d69u;  // "i3-ipc" LE
constexpr std::size_t kMaxI3PayloadBytes = 8u << 20;

enum class I3MsgType : std::uint32_t {
    Command = 0,
    GetValue = 1,
    Subscribe = 2,
    Unsubscribe = 3,
    Ping = 4,
    Pong = 5,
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
    // command("get_tree", {}) etc. Returns the parsed reply payload.
    DesktopResult<Json> command(const std::string& name, const Json& payload,
                                int timeout_ms);
    DesktopResult<Json> getValue(const std::string& name, const Json& payload,
                                 int timeout_ms);
    DesktopResult<Json> ping(int timeout_ms);

    // Subscribe to event types. After success, only pump() may read the
    // socket; subscriptions are replayed by the caller after reconnect.
    DesktopResult<void> subscribe(const std::vector<I3EventType>& types,
                                  int timeout_ms);
    DesktopResult<void> unsubscribe(const std::vector<I3EventType>& types,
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
