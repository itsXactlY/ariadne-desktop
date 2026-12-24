// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

// DesktopClient end-to-end test against an in-test fake desktopd.
//
// Loopback UDS only (sockets created under $DD_TEST_TMP); no other network.
//
// Error-mapping contract under test (see src/desktop/client.cpp header):
//   - oversized length field / non-JSON metadata / bad envelope shape
//       -> ProtocolError   (framing or envelope violation)
//   - server hangs up mid-frame (EOF before a complete frame)
//       -> Disconnected    (transport loss)
//   - server never replies -> Timeout within the call deadline
//   - error envelope passthrough -> the parsed wire code (stale_session ->
//       ErrorCode::StaleSession) + message

#include <atomic>
#include <chrono>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "desktop/client.hpp"
#include "desktop/json.hpp"
#include "desktop/protocol.hpp"
#include "test_common.hpp"

using namespace desktop;

namespace {

enum class Mode { Ok, ErrorStale, Oversized, Garbage, CloseMidway, Silent };

bool writeAll(int fd, const std::uint8_t* data, std::size_t n) {
    std::size_t off = 0;
    while (off < n) {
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

// Reads exactly one request frame (bounded 2 s, resumable via FrameReader).
bool readOneRequest(int fd, RequestEnvelope& req) {
    FrameReader reader;
    std::vector<std::uint8_t> chunk(65536);
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(2);
    for (;;) {
        WireFrame frame;
        std::string err;
        const FrameStatus st = reader.nextFrame(frame, err);
        if (st == FrameStatus::Ok) {
            return parseRequest(frame.metadata, req, err);
        }
        if (st == FrameStatus::Error) return false;
        if (std::chrono::steady_clock::now() > deadline) return false;
        struct pollfd pfd {};
        pfd.fd = fd;
        pfd.events = POLLIN;
        const int pr = ::poll(&pfd, 1, 50);
        if (pr == 0) continue;
        if (pr < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        const ssize_t n = ::recv(fd, chunk.data(), chunk.size(), 0);
        if (n > 0) {
            if (!reader.feed(chunk.data(), static_cast<std::size_t>(n))) {
                return false;
            }
            continue;
        }
        if (n == 0) return false;
        if (errno == EINTR) continue;
        return false;
    }
}

// Thread-backed fake desktopd: accepts loopback UDS connections and, per
// mode, answers one request per connection with the scripted wire behavior.
// The connection stays open for further requests (Ok/ErrorStale/Garbage/
// Oversized), proving the client may reuse it.
class FakeDesktopServer {
public:
    ~FakeDesktopServer() { stop(); }

    bool start(const std::string& path) {
        path_ = path;
        ::unlink(path.c_str());
        listen_fd_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (listen_fd_ < 0) return false;
        struct sockaddr_un addr {};
        addr.sun_family = AF_UNIX;
        std::strncpy(addr.sun_path, path.c_str(), sizeof(addr.sun_path) - 1);
        if (::bind(listen_fd_, reinterpret_cast<struct sockaddr*>(&addr),
                   sizeof(addr)) < 0) {
            return false;
        }
        if (::listen(listen_fd_, 4) < 0) return false;
        thread_ = std::thread([this] { run(); });
        return true;
    }

    void stop() {
        stop_flag_ = true;
        if (listen_fd_ >= 0) {
            ::shutdown(listen_fd_, SHUT_RDWR);
            ::close(listen_fd_);
            listen_fd_ = -1;
        }
        if (thread_.joinable()) thread_.join();
        if (!path_.empty()) ::unlink(path_.c_str());
    }

    void setMode(Mode m) { mode_.store(m, std::memory_order_relaxed); }

private:
    void run() {
        while (!stop_flag_.load(std::memory_order_relaxed)) {
            struct pollfd pfd {};
            pfd.fd = listen_fd_;
            pfd.events = POLLIN;
            const int pr = ::poll(&pfd, 1, 50);
            if (pr < 0) {
                if (errno == EINTR) continue;
                return;
            }
            if (pr == 0) continue;
            const int cfd = ::accept(listen_fd_, nullptr, nullptr);
            if (cfd < 0) continue;
            handleClient(cfd);
        }
    }

    void handleClient(int cfd) {
        for (;;) {
            RequestEnvelope req;
            if (!readOneRequest(cfd, req)) break;
            if (!respond(cfd, req)) break;
        }
        ::close(cfd);
    }

    // Returns false when the connection must be dropped after this reply.
    bool respond(int cfd, const RequestEnvelope& req) {
        const Mode mode = mode_.load(std::memory_order_relaxed);
        switch (mode) {
            case Mode::Ok: {
                ResponseEnvelope resp;
                resp.request_id = req.request_id;
                resp.ok = true;
                resp.revision = 7;
                Json::Object data;
                data["echo"] = Json::string(req.method);
                resp.data = Json::object(std::move(data));
                const std::vector<std::uint8_t> bytes =
                    encodeFrame(buildResponseFrame(resp));
                return writeAll(cfd, bytes.data(), bytes.size());
            }
            case Mode::ErrorStale: {
                const std::vector<std::uint8_t> bytes =
                    encodeFrame(buildErrorFrame(req.request_id,
                                                ErrorCode::StaleSession,
                                                "stale"));
                return writeAll(cfd, bytes.data(), bytes.size());
            }
            case Mode::Oversized: {
                // Bare header claiming metadata_length > kMaxMetadataBytes.
                std::uint8_t f[8] = {0, 0, 0, 0, 0, 0, 0, 0};
                const std::uint32_t huge =
                    static_cast<std::uint32_t>(kMaxMetadataBytes) + 1;
                f[0] = huge & 0xffu;
                f[1] = (huge >> 8) & 0xffu;
                f[2] = (huge >> 16) & 0xffu;
                f[3] = (huge >> 24) & 0xffu;
                return writeAll(cfd, f, sizeof(f));
            }
            case Mode::Garbage: {
                // Well-formed frame whose metadata is not JSON.
                WireFrame g;
                g.metadata = "this is not json";
                const std::vector<std::uint8_t> bytes = encodeFrame(g);
                return writeAll(cfd, bytes.data(), bytes.size());
            }
            case Mode::CloseMidway: {
                ResponseEnvelope resp;
                resp.request_id = req.request_id;
                const std::vector<std::uint8_t> bytes =
                    encodeFrame(buildResponseFrame(resp));
                // Send only the first 4 bytes, then hang up -> EOF mid-frame.
                if (!writeAll(cfd, bytes.data(), 4)) return false;
                return false;  // drop the connection
            }
            case Mode::Silent:
                return true;  // never reply; keep the connection open
        }
        return false;
    }

    std::string path_;
    int listen_fd_ = -1;
    std::thread thread_;
    std::atomic<bool> stop_flag_{false};
    std::atomic<Mode> mode_{Mode::Ok};
};

Json::Object makeBody(const std::string& method) {
    Json::Object body;
    body["method"] = Json::string(method);
    body["params"] = Json::object(Json::Object{});
    return body;
}

// --- Test cases ---------------------------------------------------------------

void testOpenFailure(const std::string& scratch) {
    DesktopClient client;
    auto r = client.open(scratch + "/does-not-exist.sock", 200);
    CHECK(!r.isOk());
    // No daemon at the path: NotReady, with an errno-derived message.
    CHECK(r.code() == ErrorCode::NotReady);
    CHECK(!r.message().empty());
    CHECK(!client.isOpen());
}

void testHappyRoundtrip(const std::string& scratch) {
    const std::string sock = scratch + "/happy.sock";
    FakeDesktopServer server;
    CHECK(server.start(sock));
    server.setMode(Mode::Ok);

    DesktopClient client;
    CHECK(client.open(sock, 1000).isOk());
    CHECK(client.isOpen());

    auto r = client.call(Json::object(makeBody("observe")), 1000);
    CHECK(r.isOk());
    CHECK(r.value().isObject());
    CHECK(r.value().contains("echo"));
    if (r.isOk() && r.value().contains("echo")) {
        CHECK(r.value()["echo"].asString() == "observe");
    }

    // A second call roundtrips independently with a freshly generated
    // request_id. (The daemon serves one request per connection and closes
    // it, so this call transparently gets its own fresh connection.)
    auto r2 = client.call(Json::object(makeBody("screenshot.capture")), 1000);
    CHECK(r2.isOk());
    CHECK(r2.value().contains("echo"));
    if (r2.isOk() && r2.value().contains("echo")) {
        CHECK(r2.value()["echo"].asString() == "screenshot.capture");
    }

    client.close();
    CHECK(!client.isOpen());
    server.stop();
}

void testErrorPassthrough(const std::string& scratch) {
    const std::string sock = scratch + "/err.sock";
    FakeDesktopServer server;
    CHECK(server.start(sock));
    server.setMode(Mode::ErrorStale);

    DesktopClient client;
    CHECK(client.open(sock, 1000).isOk());

    auto r = client.call(Json::object(makeBody("observe")), 1000);
    CHECK(!r.isOk());
    // Wire code "stale_session" must map to ErrorCode::StaleSession and the
    // wire message must pass through verbatim.
    CHECK(r.code() == ErrorCode::StaleSession);
    CHECK(r.message() == "stale");

    client.close();
    server.stop();
}

void testFramingAndTransportErrors(const std::string& scratch) {
    // (a) Oversized length field -> ProtocolError (framing violation).
    {
        const std::string sock = scratch + "/oversized.sock";
        FakeDesktopServer server;
        CHECK(server.start(sock));
        server.setMode(Mode::Oversized);
        DesktopClient client;
        CHECK(client.open(sock, 1000).isOk());
        auto r = client.call(Json::object(makeBody("observe")), 1000);
        CHECK(!r.isOk());
        CHECK(r.code() == ErrorCode::ProtocolError);
        client.close();
        server.stop();
    }
    // (b) Well-formed frame, non-JSON metadata -> ProtocolError.
    {
        const std::string sock = scratch + "/garbage.sock";
        FakeDesktopServer server;
        CHECK(server.start(sock));
        server.setMode(Mode::Garbage);
        DesktopClient client;
        CHECK(client.open(sock, 1000).isOk());
        auto r = client.call(Json::object(makeBody("observe")), 1000);
        CHECK(!r.isOk());
        CHECK(r.code() == ErrorCode::ProtocolError);
        client.close();
        server.stop();
    }
    // (c) Server hangs up mid-frame -> Disconnected (transport loss).
    {
        const std::string sock = scratch + "/midway.sock";
        FakeDesktopServer server;
        CHECK(server.start(sock));
        server.setMode(Mode::CloseMidway);
        DesktopClient client;
        CHECK(client.open(sock, 1000).isOk());
        auto r = client.call(Json::object(makeBody("observe")), 1000);
        CHECK(!r.isOk());
        CHECK(r.code() == ErrorCode::Disconnected);
        client.close();
        server.stop();
    }
    // (d) call() without open() -> Disconnected, no crash.
    {
        DesktopClient client;
        auto r = client.call(Json::object(makeBody("observe")), 100);
        CHECK(!r.isOk());
        CHECK(r.code() == ErrorCode::Disconnected);
    }
}

void testSilentServerTimeout(const std::string& scratch) {
    const std::string sock = scratch + "/silent.sock";
    FakeDesktopServer server;
    CHECK(server.start(sock));
    server.setMode(Mode::Silent);

    DesktopClient client;
    CHECK(client.open(sock, 1000).isOk());

    const auto t0 = std::chrono::steady_clock::now();
    auto r = client.call(Json::object(makeBody("observe")), 500);
    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - t0)
                                .count();
    CHECK(!r.isOk());
    CHECK(r.code() == ErrorCode::Timeout);
    // Bounded: the 500 ms deadline must actually cap the wait.
    CHECK(elapsed_ms >= 400);
    CHECK(elapsed_ms < 3000);

    client.close();
    server.stop();
}

}  // namespace

int main() {
    const std::string scratch = ddtest::scratchDir("client");

    testOpenFailure(scratch);
    testHappyRoundtrip(scratch);
    testErrorPassthrough(scratch);
    testFramingAndTransportErrors(scratch);
    testSilentServerTimeout(scratch);

    return ddtest::finish("client");
}