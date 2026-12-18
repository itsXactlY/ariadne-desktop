// I3IpcClient — native i3 IPC framing + client (PLAN.md §5).
//
// Wire format: the four ASCII bytes "i3-ipc", then payload_length (uint32
// LE), then message_type (uint32 LE), then the payload. The header constant
// kI3Magic (0x69332d69) is the big-endian reading of those four bytes; the
// wire carries the literal byte string "i3-ipc" (as real i3 does), so we
// encode/compare the literal here.

#include "desktop/i3_ipc.hpp"

#include <cerrno>
#include <cstring>
#include <ctime>
#include <utility>

#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace desktop {

namespace {

constexpr std::size_t kHeaderBytes = 12;  // magic(4) + length(4) + type(4)
constexpr std::size_t kReadChunk = 65536;

long long nowMs() {
    struct timespec ts {};
    ::clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<long long>(ts.tv_sec) * 1000 +
           static_cast<long long>(ts.tv_nsec) / 1000000;
}

void putLE32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xffu));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xffu));
    out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xffu));
    out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xffu));
}

std::uint32_t getLE32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

bool magicMatches(const std::uint8_t* p) {
    return p[0] == 'i' && p[1] == '3' && p[2] == '-' && p[3] == 'i';
}

const char* eventName(I3EventType t) {
    switch (t) {
        case I3EventType::Workspace: return "workspace";
        case I3EventType::Output: return "output";
        case I3EventType::Mode: return "mode";
        case I3EventType::Window: return "window";
        case I3EventType::Barconfig: return "barconfig";
    }
    return "workspace";
}

}  // namespace

std::vector<std::uint8_t> encodeI3Frame(std::uint32_t type,
                                        const std::string& payload) {
    std::vector<std::uint8_t> out;
    out.reserve(kHeaderBytes + payload.size());
    out.push_back('i');
    out.push_back('3');
    out.push_back('-');
    out.push_back('i');
    putLE32(out, static_cast<std::uint32_t>(payload.size()));
    putLE32(out, type);
    for (char c : payload) {
        out.push_back(static_cast<std::uint8_t>(c));
    }
    return out;
}

// --- I3FrameReader ---------------------------------------------------------

bool I3FrameReader::feed(const std::uint8_t* data, std::size_t n) {
    if (failed_) return false;
    buf_.insert(buf_.end(), data, data + n);
    return true;
}

bool I3FrameReader::nextFrame(I3Frame& out, std::string& err) {
    if (failed_) {
        err = "frame reader already failed";
        return false;
    }
    if (buf_.size() < kHeaderBytes) return false;  // need more data
    if (!magicMatches(buf_.data())) {
        failed_ = true;
        err = "bad i3-ipc magic";
        return false;
    }
    const std::uint32_t length = getLE32(buf_.data() + 4);
    if (length > kMaxI3PayloadBytes) {
        failed_ = true;
        err = "payload length exceeds cap";
        return false;
    }
    const std::size_t total = kHeaderBytes + length;
    if (buf_.size() < total) return false;  // incomplete frame
    out.type = getLE32(buf_.data() + 8);
    out.payload.assign(reinterpret_cast<const char*>(buf_.data()) + kHeaderBytes,
                       length);
    buf_.erase(buf_.begin(),
               buf_.begin() + static_cast<std::ptrdiff_t>(total));
    return true;
}

// --- I3Event ----------------------------------------------------------------

bool parseI3Event(std::uint32_t wire_type, const std::string& payload,
                  I3Event& out, std::string& err) {
    Json j;
    if (!Json::parse(payload, j, err)) {
        err = "event payload is not valid JSON: " + err;
        return false;
    }
    if (!j.isObject()) {
        err = "event payload is not a JSON object";
        return false;
    }
    out.type = static_cast<I3EventType>(wire_type);
    out.change = 0;
    if (j.contains("change") && j["change"].isInteger()) {
        out.change = static_cast<int>(j["change"].asInteger());
    }
    out.payload = std::move(j);
    return true;
}

// --- I3IpcClient -----------------------------------------------------------

I3IpcClient::~I3IpcClient() {
    disconnect();
}

void I3IpcClient::disconnect() {
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
    subscribed_ = false;
    reader_ = I3FrameReader();
}

DesktopResult<void> I3IpcClient::connect(const std::string& socket_path,
                                         int timeout_ms) {
    disconnect();
    if (socket_path.empty() ||
        socket_path.size() >= sizeof(std::declval<struct sockaddr_un>().sun_path)) {
        return DesktopResult<void>::makeError(
            ErrorCode::NotReady, "socket path invalid");
    }

    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        return DesktopResult<void>::makeError(ErrorCode::NotReady,
                                              std::string("socket: ") +
                                                  std::strerror(errno));
    }
    ::fcntl(fd, F_SETFL, O_NONBLOCK);

    struct sockaddr_un addr {};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, socket_path.c_str(), socket_path.size() + 1);

    const int rc = ::connect(fd, reinterpret_cast<struct sockaddr*>(&addr),
                             sizeof(addr));
    if (rc < 0) {
        if (errno != EINPROGRESS) {
            ::close(fd);
            return DesktopResult<void>::makeError(
                ErrorCode::NotReady,
                std::string("connect: ") + std::strerror(errno));
        }
        // Deadline-bounded connect completion.
        const long long deadline = nowMs() + timeout_ms;
        for (;;) {
            struct pollfd pfd {};
            pfd.fd = fd;
            pfd.events = POLLOUT;
            long long remaining = deadline - nowMs();
            if (remaining < 0) remaining = 0;
            const int pr = ::poll(&pfd, 1, static_cast<int>(remaining));
            if (pr == 0) {
                ::close(fd);
                return DesktopResult<void>::makeError(
                    ErrorCode::NotReady, "connect timeout");
            }
            if (pr < 0) {
                if (errno == EINTR) continue;
                ::close(fd);
                return DesktopResult<void>::makeError(
                    ErrorCode::NotReady,
                    std::string("connect poll: ") + std::strerror(errno));
            }
            int soerr = 0;
            socklen_t len = sizeof(soerr);
            ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &len);
            if (soerr != 0) {
                ::close(fd);
                return DesktopResult<void>::makeError(
                    ErrorCode::NotReady,
                    std::string("connect: ") + std::strerror(soerr));
            }
            break;
        }
    }

    fd_ = fd;
    return DesktopResult<void>::makeOk();
}

bool I3IpcClient::sendFrame(std::uint32_t type, const std::string& payload,
                            int timeout_ms) {
    if (fd_ < 0) return false;
    const std::vector<std::uint8_t> frame = encodeI3Frame(type, payload);
    const long long deadline = nowMs() + timeout_ms;
    std::size_t off = 0;
    while (off < frame.size()) {
        struct pollfd pfd {};
        pfd.fd = fd_;
        pfd.events = POLLOUT;
        long long remaining = deadline - nowMs();
        if (remaining < 0) remaining = 0;
        const int pr = ::poll(&pfd, 1, static_cast<int>(remaining));
        if (pr == 0) {
            disconnect();  // deadline expired mid-send: stream is suspect
            return false;
        }
        if (pr < 0) {
            if (errno == EINTR) continue;
            disconnect();
            return false;
        }
        const ssize_t n = ::write(fd_, frame.data() + off, frame.size() - off);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
                continue;
            }
            disconnect();
            return false;
        }
        off += static_cast<std::size_t>(n);
    }
    return true;
}

DesktopResult<Json> I3IpcClient::readReply(int timeout_ms) {
    if (fd_ < 0) {
        return DesktopResult<Json>::makeError(ErrorCode::Disconnected,
                                              "not connected");
    }
    const long long deadline = nowMs() + timeout_ms;
    std::vector<std::uint8_t> chunk(kReadChunk);
    for (;;) {
        I3Frame frame;
        std::string err;
        if (reader_.nextFrame(frame, err)) {
            Json j;
            std::string jerr;
            if (!Json::parse(frame.payload, j, jerr)) {
                disconnect();
                return DesktopResult<Json>::makeError(
                    ErrorCode::ProtocolError, "reply payload not JSON: " + jerr);
            }
            return DesktopResult<Json>::makeOk(std::move(j));
        }
        if (reader_.failed()) {
            disconnect();
            return DesktopResult<Json>::makeError(ErrorCode::ProtocolError, err);
        }
        long long remaining = deadline - nowMs();
        if (remaining <= 0) {
            disconnect();
            return DesktopResult<Json>::makeError(ErrorCode::Timeout,
                                                  "reply timeout");
        }
        struct pollfd pfd {};
        pfd.fd = fd_;
        pfd.events = POLLIN;
        const int pr = ::poll(&pfd, 1, static_cast<int>(remaining));
        if (pr == 0) {
            disconnect();
            return DesktopResult<Json>::makeError(ErrorCode::Timeout,
                                                  "reply timeout");
        }
        if (pr < 0) {
            if (errno == EINTR) continue;
            disconnect();
            return DesktopResult<Json>::makeError(
                ErrorCode::Disconnected,
                std::string("poll: ") + std::strerror(errno));
        }
        const ssize_t n = ::recv(fd_, chunk.data(), chunk.size(), 0);
        if (n > 0) {
            reader_.feed(chunk.data(), static_cast<std::size_t>(n));
            continue;
        }
        if (n == 0) {
            disconnect();
            return DesktopResult<Json>::makeError(ErrorCode::Disconnected,
                                                  "server closed connection");
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) continue;
        disconnect();
        return DesktopResult<Json>::makeError(
            ErrorCode::Disconnected,
            std::string("recv: ") + std::strerror(errno));
    }
}

static Json commandPayload(const std::string& name, const Json& payload) {
    Json::Object obj;
    obj["command"] = Json::string(name);
    if (payload.isObject()) {
        for (const auto& kv : payload.asObject()) obj[kv.first] = kv.second;
    }
    return Json::object(std::move(obj));
}

DesktopResult<Json> I3IpcClient::command(const std::string& name,
                                         const Json& payload,
                                         int timeout_ms) {
    if (fd_ < 0) {
        return DesktopResult<Json>::makeError(ErrorCode::Disconnected,
                                              "not connected");
    }
    if (!sendFrame(static_cast<std::uint32_t>(I3MsgType::Command),
                   commandPayload(name, payload).serialize(), timeout_ms)) {
        return DesktopResult<Json>::makeError(
            ErrorCode::Disconnected, "send failed (timeout or lost connection)");
    }
    return readReply(timeout_ms);
}

DesktopResult<Json> I3IpcClient::getValue(const std::string& name,
                                          const Json& payload,
                                          int timeout_ms) {
    if (fd_ < 0) {
        return DesktopResult<Json>::makeError(ErrorCode::Disconnected,
                                              "not connected");
    }
    Json::Object obj;
    obj["name"] = Json::string(name);
    if (payload.isObject()) {
        for (const auto& kv : payload.asObject()) {
            if (kv.first != "name") obj[kv.first] = kv.second;
        }
    }
    if (!sendFrame(static_cast<std::uint32_t>(I3MsgType::GetValue),
                   Json::object(std::move(obj)).serialize(), timeout_ms)) {
        return DesktopResult<Json>::makeError(
            ErrorCode::Disconnected, "send failed (timeout or lost connection)");
    }
    return readReply(timeout_ms);
}

DesktopResult<Json> I3IpcClient::ping(int timeout_ms) {
    if (fd_ < 0) {
        return DesktopResult<Json>::makeError(ErrorCode::Disconnected,
                                              "not connected");
    }
    if (!sendFrame(static_cast<std::uint32_t>(I3MsgType::Ping), "{}",
                   timeout_ms)) {
        return DesktopResult<Json>::makeError(
            ErrorCode::Disconnected, "send failed (timeout or lost connection)");
    }
    return readReply(timeout_ms);
}

DesktopResult<void> I3IpcClient::subscribe(const std::vector<I3EventType>& types,
                                           int timeout_ms) {
    if (fd_ < 0) {
        return DesktopResult<void>::makeError(ErrorCode::Disconnected,
                                              "not connected");
    }
    Json::Array arr;
    arr.reserve(types.size());
    for (I3EventType t : types) arr.push_back(Json::string(eventName(t)));
    if (!sendFrame(static_cast<std::uint32_t>(I3MsgType::Subscribe),
                   Json::array(std::move(arr)).serialize(), timeout_ms)) {
        return DesktopResult<void>::makeError(
            ErrorCode::Disconnected, "subscribe send failed");
    }
    subscribed_ = true;
    return DesktopResult<void>::makeOk();
}

DesktopResult<void> I3IpcClient::unsubscribe(
    const std::vector<I3EventType>& types, int timeout_ms) {
    if (fd_ < 0) {
        return DesktopResult<void>::makeError(ErrorCode::Disconnected,
                                              "not connected");
    }
    Json::Array arr;
    arr.reserve(types.size());
    for (I3EventType t : types) arr.push_back(Json::string(eventName(t)));
    if (!sendFrame(static_cast<std::uint32_t>(I3MsgType::Unsubscribe),
                   Json::array(std::move(arr)).serialize(), timeout_ms)) {
        return DesktopResult<void>::makeError(
            ErrorCode::Disconnected, "unsubscribe send failed");
    }
    subscribed_ = false;
    return DesktopResult<void>::makeOk();
}

bool I3IpcClient::pump(std::vector<I3Event>& out, int poll_ms) {
    if (fd_ < 0) return false;

    if (poll_ms > 0) {
        struct pollfd pfd {};
        pfd.fd = fd_;
        pfd.events = POLLIN;
        const int pr = ::poll(&pfd, 1, poll_ms);
        if (pr == 0) return true;  // nothing arrived within the budget
        if (pr < 0 && errno != EINTR) {
            disconnect();
            return false;
        }
    }

    std::vector<std::uint8_t> chunk(kReadChunk);
    for (;;) {
        // Drain complete frames from whatever is buffered.
        I3Frame frame;
        std::string err;
        while (reader_.nextFrame(frame, err)) {
            I3Event ev;
            if (!parseI3Event(frame.type, frame.payload, ev, err)) {
                disconnect();
                return false;
            }
            out.push_back(std::move(ev));
        }
        if (reader_.failed()) {
            disconnect();
            return false;
        }

        const ssize_t n = ::recv(fd_, chunk.data(), chunk.size(), 0);
        if (n > 0) {
            reader_.feed(chunk.data(), static_cast<std::size_t>(n));
            continue;
        }
        if (n == 0) {
            disconnect();  // EOF: connection lost
            return false;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) break;
        disconnect();
        return false;
    }
    return true;
}

}  // namespace desktop