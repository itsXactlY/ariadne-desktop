// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

// DesktopClient — the C++ UDS client (PLAN.md §9.1, §13.2).
//
// Not thread-safe. Each call() owns its connection: the daemon serves exactly
// one request per connection and closes it (one-shot, server.cpp), so every
// call() connects, sends one frame, reads one response, and closes — bounded
// by the call deadline.
// Framing is the shared WireFrame format (protocol.hpp); the response
// envelope is parsed here because protocol.hpp ships only the request-side
// parser.
//
// Error mapping (pinned by tests/client_test.cpp):
//   - transport loss / EOF mid-call / poll error   -> Disconnected
//   - deadline expiry before a complete frame      -> Timeout
//   - oversized length field, non-JSON metadata,
//     bad envelope shape, unknown wire error code  -> ProtocolError
//   - malformed call() body (no string "method")   -> InvalidRequest

#include "desktop/client.hpp"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "desktop/protocol.hpp"

namespace desktop {

namespace {

constexpr std::size_t kReadChunk = 65536;

long long nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// Write the whole buffer within the deadline. Returns false on timeout,
// poll error or write error (caller drops the connection).
bool writeAll(int fd, const std::uint8_t* data, std::size_t n,
              long long deadline) {
    std::size_t off = 0;
    while (off < n) {
        struct pollfd pfd {};
        pfd.fd = fd;
        pfd.events = POLLOUT;
        long long remaining = deadline - nowMs();
        if (remaining < 0) remaining = 0;
        const int pr = ::poll(&pfd, 1, static_cast<int>(remaining));
        if (pr == 0) return false;
        if (pr < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        const ssize_t w = ::write(fd, data + off, n - off);
        if (w < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
                continue;
            }
            return false;
        }
        if (w == 0) return false;
        off += static_cast<std::size_t>(w);
    }
    return true;
}

// "c" + monotonic counter + 8 hex digits of randomness.
std::string makeRequestId() {
    static std::atomic<unsigned long long> counter{0};
    static std::random_device rd;
    char buf[40];
    std::snprintf(buf, sizeof(buf), "c%llu-%08x",
                  counter.fetch_add(1), rd() & 0xffffffffu);
    return buf;
}

// Parse one response envelope from metadata JSON text. request_id must match
// the one we sent (stale/mismatched responses are protocol violations).
DesktopResult<Json> parseResponseEnvelope(const std::string& metadata,
                                          const std::string& request_id) {
    Json root;
    std::string jerr;
    if (!Json::parse(metadata, root, jerr)) {
        return DesktopResult<Json>::makeError(
            ErrorCode::ProtocolError,
            "response metadata is not JSON: " + jerr);
    }
    if (!root.isObject()) {
        return DesktopResult<Json>::makeError(
            ErrorCode::ProtocolError, "response must be a JSON object");
    }
    if (!root.contains("protocol_version") ||
        !root["protocol_version"].isNumber() ||
        static_cast<int>(root["protocol_version"].asNumber()) !=
            kProtocolVersion) {
        return DesktopResult<Json>::makeError(
            ErrorCode::ProtocolError, "unsupported protocol_version");
    }
    if (!root.contains("request_id") || !root["request_id"].isString() ||
        root["request_id"].asString() != request_id) {
        return DesktopResult<Json>::makeError(
            ErrorCode::ProtocolError, "request_id mismatch or missing");
    }
    if (!root.contains("ok") || !root["ok"].isBool()) {
        return DesktopResult<Json>::makeError(
            ErrorCode::ProtocolError, "missing ok field");
    }
    if (root["ok"].asBool()) {
        if (!root.contains("data") || !root["data"].isObject()) {
            return DesktopResult<Json>::makeError(
                ErrorCode::ProtocolError,
                "ok response must carry an object data field");
        }
        return DesktopResult<Json>::makeOk(root["data"]);
    }
    if (!root.contains("error") || !root["error"].isObject()) {
        return DesktopResult<Json>::makeError(
            ErrorCode::ProtocolError,
            "failed response must carry an error object");
    }
    Json& err = root["error"];
    if (!err.contains("code") || !err["code"].isString()) {
        return DesktopResult<Json>::makeError(
            ErrorCode::ProtocolError, "error object missing string code");
    }
    std::string message;
    if (err.contains("message") && err["message"].isString()) {
        message = err["message"].asString();
    }
    ErrorCode code;
    if (!parseErrorCodeString(err["code"].asString(), code)) {
        return DesktopResult<Json>::makeError(
            ErrorCode::ProtocolError,
            "unknown wire error code: " + err["code"].asString());
    }
    return DesktopResult<Json>::makeError(code, std::move(message));
}

}  // namespace

DesktopClient::~DesktopClient() { close(); }

void DesktopClient::close() {
    if (fd_ >= 0) {
        ::shutdown(fd_, SHUT_RDWR);
        ::close(fd_);
        fd_ = -1;
    }
}

DesktopResult<void> DesktopClient::open(const std::string& socket_path,
                                        int timeout_ms) {
    close();
    if (socket_path.empty() ||
        socket_path.size() >=
            sizeof(std::declval<struct sockaddr_un>().sun_path)) {
        return DesktopResult<void>::makeError(ErrorCode::Unavailable,
                                              "socket path invalid");
    }

    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        return DesktopResult<void>::makeError(
            ErrorCode::Unavailable,
            std::string("socket: ") + std::strerror(errno));
    }
    ::fcntl(fd, F_SETFL, O_NONBLOCK);

    struct sockaddr_un addr {};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, socket_path.c_str(), socket_path.size() + 1);

    const int rc = ::connect(fd, reinterpret_cast<struct sockaddr*>(&addr),
                             sizeof(addr));
    if (rc < 0) {
        if (errno != EINPROGRESS) {
            const int err = errno;
            ::close(fd);
            // ENOENT/ECONNREFUSED: the socket file is there but no daemon is
            // listening -> NotReady. Anything else (permissions, path issues,
            // ...) -> Unavailable.
            const ErrorCode code =
                (err == ENOENT || err == ECONNREFUSED) ? ErrorCode::NotReady
                                                       : ErrorCode::Unavailable;
            return DesktopResult<void>::makeError(
                code, std::string("connect: ") + std::strerror(err));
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
                return DesktopResult<void>::makeError(ErrorCode::NotReady,
                                                      "connect timeout");
            }
            if (pr < 0) {
                if (errno == EINTR) continue;
                ::close(fd);
                return DesktopResult<void>::makeError(
                    ErrorCode::Unavailable,
                    std::string("connect poll: ") + std::strerror(errno));
            }
            int soerr = 0;
            socklen_t len = sizeof(soerr);
            ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &len);
            if (soerr != 0) {
                ::close(fd);
                const ErrorCode code =
                    (soerr == ENOENT || soerr == ECONNREFUSED)
                        ? ErrorCode::NotReady
                        : ErrorCode::Unavailable;
                return DesktopResult<void>::makeError(
                    code, std::string("connect: ") + std::strerror(soerr));
            }
            break;
        }
    }

    fd_ = fd;
    // Remember the registered path: under the daemon's one-shot contract
    // every call() re-establishes its own connection.
    socket_path_ = socket_path;
    return DesktopResult<void>::makeOk();
}

DesktopResult<Json> DesktopClient::callWithBinary(const Json& params,
                                                  int timeout_ms,
                                                  std::vector<std::uint8_t>* binary_out) {
    // The daemon serves exactly one request per connection and then closes it
    // (server.cpp handleClientReadable: one-shot). Every call() therefore owns
    // its connection: open() registers and validates the socket path, and
    // call() (re)connects, sends one frame, reads one response, and closes —
    // whatever the outcome.
    if (socket_path_.empty()) {
        return DesktopResult<Json>::makeError(ErrorCode::Disconnected,
                                              "not connected");
    }
    if (!params.isObject() || !params.contains("method") ||
        !params.asObject().at("method").isString()) {
        return DesktopResult<Json>::makeError(
            ErrorCode::InvalidRequest,
            "call body must be an object with a string \"method\"");
    }

    // One-shot connection guard: whatever fd this call ends up holding is
    // closed on every exit path (success, error, or timeout).
    struct CloseOnExit {
        DesktopClient* self;
        ~CloseOnExit() { self->close(); }
    } guard{this};

    // timeout_ms bounds the whole roundtrip: connect, send one frame, read one
    // response frame (client.hpp contract).
    const long long deadline = nowMs() + timeout_ms;

    if (fd_ < 0) {
        const long long remaining = deadline - nowMs();
        if (remaining <= 0) {
            return DesktopResult<Json>::makeError(
                ErrorCode::Timeout, "call deadline expired before connect");
        }
        DesktopResult<void> o =
            open(socket_path_, static_cast<int>(remaining));
        if (!o.isOk()) {
            return DesktopResult<Json>::makeError(
                o.code(), "connect failed: " + o.message());
        }
    }

    // Envelope: {protocol_version, request_id, method, params}.
    const std::string request_id = makeRequestId();
    Json::Object req;
    req["protocol_version"] = Json::integer(kProtocolVersion);
    req["request_id"] = Json::string(request_id);
    req["method"] = Json::string(params.asObject().at("method").asString());
    if (params.contains("params")) {
        const Json& body_params = params.asObject().at("params");
        if (!body_params.isObject()) {
            return DesktopResult<Json>::makeError(
                ErrorCode::InvalidRequest,
                "call body \"params\" must be an object");
        }
        req["params"] = body_params;
    } else {
        req["params"] = Json::object(Json::Object{});
    }

    WireFrame out;
    out.metadata = Json::object(std::move(req)).serialize();
    const std::vector<std::uint8_t> bytes = encodeFrame(out);
    if (!writeAll(fd_, bytes.data(), bytes.size(), deadline)) {
        return DesktopResult<Json>::makeError(
            ErrorCode::Disconnected,
            "send failed (deadline expired or connection lost)");
    }

    // Read exactly one response frame, bounded by the deadline. Reads are
    // resumable via FrameReader; a read is NOT one frame.
    FrameReader reader;
    std::vector<std::uint8_t> chunk(kReadChunk);
    for (;;) {
        WireFrame frame;
        std::string err;
        const FrameStatus st = reader.nextFrame(frame, err);
        if (st == FrameStatus::Ok) {
            auto r = parseResponseEnvelope(frame.metadata, request_id);
            // §5.3: binary rides the frame's second stream, never the JSON
            // envelope. When the caller asked for it, hand the bytes over
            // (moved) and return a pure-metadata envelope.
            if (r.isOk() && !frame.binary.empty()) {
                if (binary_out != nullptr) *binary_out = std::move(frame.binary);
            }
            return r;
        }
        if (st == FrameStatus::Error) {
            // Sticky framing violation (e.g. oversized length field).
            return DesktopResult<Json>::makeError(ErrorCode::ProtocolError,
                                                  "server closed connection");
        }
        long long remaining = deadline - nowMs();
        if (remaining <= 0) {
            return DesktopResult<Json>::makeError(ErrorCode::Timeout,
                                                  "response timeout");
        }
        struct pollfd pfd {};
        pfd.fd = fd_;
        pfd.events = POLLIN;
        const int pr = ::poll(&pfd, 1, static_cast<int>(remaining));
        if (pr == 0) {
            return DesktopResult<Json>::makeError(ErrorCode::Timeout,
                                                  "response timeout");
        }
        if (pr < 0) {
            if (errno == EINTR) continue;
            return DesktopResult<Json>::makeError(
                ErrorCode::Disconnected,
                std::string("poll: ") + std::strerror(errno));
        }
        const ssize_t n = ::recv(fd_, chunk.data(), chunk.size(), 0);
        if (n > 0) {
            if (!reader.feed(chunk.data(), static_cast<std::size_t>(n))) {
                return DesktopResult<Json>::makeError(
                    ErrorCode::ProtocolError, "frame exceeds size limits");
            }
            continue;
        }
        if (n == 0) {
            return DesktopResult<Json>::makeError(
                ErrorCode::Disconnected, "server closed connection");
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) continue;
        return DesktopResult<Json>::makeError(
            ErrorCode::Disconnected,
            std::string("recv: ") + std::strerror(errno));
    }
}

DesktopResult<Json> DesktopClient::call(const Json& params, int timeout_ms) {
    return callWithBinary(params, timeout_ms, nullptr);
}

DesktopResult<Json> DesktopClient::call(const Json& body, int timeout_ms,
                                        std::vector<std::uint8_t>* binary_out) {
    return callWithBinary(body, timeout_ms, binary_out);
}

}  // namespace desktop