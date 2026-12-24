// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

#pragma once
// Thread-backed fake i3 IPC server for tests (extracted from i3_ipc_test.cpp).
//
// Speaks the REAL i3 IPC protocol (verified against i3 4.25.1):
//   0 COMMAND         -> [{"success":true}] (or scripted failure)
//   1 GET_WORKSPACES  -> canned workspaces array
//   2 SUBSCRIBE       -> {"success":true}, then events injectable
//   4 GET_TREE        -> canned tree object
//   7 GET_VERSION     -> canned version object (stallable for timeouts)
// No UNSUBSCRIBE / PING-PONG exists in i3; a subscription ends at disconnect.
// Pure std::thread + POSIX sockets, no X11.

#include <atomic>
#include <chrono>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "desktop/i3_ipc.hpp"
#include "desktop/json.hpp"

namespace ddf {

inline constexpr std::size_t kHeader = 14;  // magic(6) + length(4) + type(4)

inline bool writeAll(int fd, const std::uint8_t* data, std::size_t n) {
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

enum class ReadStatus { Frame, Timeout, Dead };

enum class Io { Complete, Timeout, Eof, Error };

// Reads exactly n bytes; SO_RCVTIMEO must be set by the caller. Distinguishes
// idle timeout (retry) from EOF/error (connection dead) by return value.
inline Io readExact(int fd, std::uint8_t* out, std::size_t n) {
    std::size_t off = 0;
    while (off < n) {
        const ssize_t r = ::recv(fd, out + off, n - off, 0);
        if (r > 0) {
            off += static_cast<std::size_t>(r);
            continue;
        }
        if (r == 0) return Io::Eof;
        if (errno == EAGAIN || errno == EWOULDBLOCK) return Io::Timeout;
        if (errno == EINTR) continue;
        return Io::Error;
    }
    return Io::Complete;
}

// Frame result of the fake server's read side.
struct ServerFrame {
    ReadStatus status = ReadStatus::Dead;
    desktop::I3Frame frame;
};

inline ServerFrame readFrame(int fd) {
    ServerFrame sf;
    std::uint8_t header[kHeader];
    const Io head = readExact(fd, header, kHeader);
    if (head == Io::Timeout) {
        sf.status = ReadStatus::Timeout;
        return sf;
    }
    if (head != Io::Complete) return sf;  // Dead
    if (!(header[0] == 'i' && header[1] == '3' && header[2] == '-' &&
          header[3] == 'i' && header[4] == 'p' && header[5] == 'c')) {
        return sf;  // Dead: bad magic
    }
    const std::uint32_t len = static_cast<std::uint32_t>(header[6]) |
                              (static_cast<std::uint32_t>(header[7]) << 8) |
                              (static_cast<std::uint32_t>(header[8]) << 16) |
                              (static_cast<std::uint32_t>(header[9]) << 24);
    if (len > desktop::kMaxI3PayloadBytes) return sf;  // Dead: oversized
    std::vector<std::uint8_t> payload(len);
    if (len > 0) {
        const Io body = readExact(fd, payload.data(), len);
        if (body == Io::Timeout) {
            sf.status = ReadStatus::Timeout;
            return sf;
        }
        if (body != Io::Complete) return sf;  // Dead
    }
    sf.status = ReadStatus::Frame;
    sf.frame.type = static_cast<std::uint32_t>(header[10]) |
                    (static_cast<std::uint32_t>(header[11]) << 8) |
                    (static_cast<std::uint32_t>(header[12]) << 16) |
                    (static_cast<std::uint32_t>(header[13]) << 24);
    sf.frame.payload.assign(reinterpret_cast<const char*>(payload.data()), len);
    return sf;
}

// Thread-backed fake i3 IPC server. Speaks the real i3 protocol; canned
// replies for GET_WORKSPACES/GET_TREE/GET_VERSION, scripted COMMAND failure,
// events injectable from the test, connection counting for reconnect tests.
class FakeI3Server {
public:
    ~FakeI3Server() { stop(); }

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
        stop_flag_ = false;
        thread_ = std::thread([this] { run(); });
        return true;
    }

    void stop() {
        {
            std::lock_guard<std::mutex> lk(mtx_);
            stop_flag_ = true;
            if (client_fd_ >= 0) {
                ::shutdown(client_fd_, SHUT_RDWR);  // unblock the handler
                client_fd_ = -1;
            }
        }
        if (thread_.joinable()) thread_.join();
        {
            std::lock_guard<std::mutex> lk(mtx_);
            if (listen_fd_ >= 0) {
                ::close(listen_fd_);
                listen_fd_ = -1;
            }
        }
        if (!path_.empty()) ::unlink(path_.c_str());
    }

    void setTreeReply(std::string j) { tree_reply_ = std::move(j); }
    void setWorkspacesReply(std::string j) { workspaces_reply_ = std::move(j); }
    void setVersionReply(std::string j) { version_reply_ = std::move(j); }
    void setStallVersions(bool s) { stall_versions_ = s; }
    // When non-empty, every COMMAND is answered with this failure text.
    void failCommand(std::string e) { fail_command_ = std::move(e); }
    // Number of client connections accepted so far (reconnect assertions).
    int connectionCount() const { return connection_count_.load(); }

    bool injectEvent(std::uint32_t wire_type, const std::string& payload) {
        std::lock_guard<std::mutex> lk(mtx_);
        if (client_fd_ < 0 || stop_flag_) return false;
        const std::vector<std::uint8_t> frame =
            desktop::encodeI3Frame(wire_type, payload);
        return writeAll(client_fd_, frame.data(), frame.size());
    }

    // Simulate connection loss: half-close the client side; the handler
    // thread performs the actual close.
    void closeClient() {
        std::lock_guard<std::mutex> lk(mtx_);
        if (client_fd_ >= 0) {
            ::shutdown(client_fd_, SHUT_RDWR);
            client_fd_ = -1;
        }
    }

    bool sawSubscribe() const { return saw_subscribe_.load(); }

    // Wait until the handler thread has accepted a client connection.
    bool waitClientConnected(int timeout_ms = 2000) {
        return waitUntil([&] {
            std::lock_guard<std::mutex> lk(mtx_);
            return client_fd_ >= 0;
        }, timeout_ms);
    }

    // Wait until the handler thread has processed (or stopped processing)
    // a SUBSCRIBE with the given expected state.
    bool waitSubscribe(bool expect, int timeout_ms = 2000) {
        return waitUntil([&] { return saw_subscribe_.load() == expect; },
                         timeout_ms);
    }

    // Wait until at least n client connections have been accepted.
    bool waitConnections(int n, int timeout_ms = 2000) {
        return waitUntil([&] { return connection_count_.load() >= n; },
                         timeout_ms);
    }

private:
    void run() {
        for (;;) {
            {
                std::lock_guard<std::mutex> lk(mtx_);
                if (stop_flag_) return;
            }
            struct pollfd pfd {};
            pfd.fd = listen_fd_;
            pfd.events = POLLIN;
            const int pr = ::poll(&pfd, 1, 100);
            if (pr < 0) {
                if (errno == EINTR) continue;
                return;
            }
            if (pr == 0) continue;
            const int cfd = ::accept(listen_fd_, nullptr, nullptr);
            if (cfd < 0) {
                if (errno == EINTR) continue;
                return;
            }
            handleClient(cfd);
        }
    }

    void handleClient(int cfd) {
        {
            std::lock_guard<std::mutex> lk(mtx_);
            if (client_fd_ >= 0 && client_fd_ != cfd) ::close(client_fd_);
            client_fd_ = cfd;
        }
        connection_count_.fetch_add(1);
        struct timeval tv {};
        tv.tv_usec = 100000;  // 100 ms idle poll slice
        ::setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        for (;;) {
            bool stop = false;
            {
                std::lock_guard<std::mutex> lk(mtx_);
                stop = stop_flag_;
            }
            if (stop) break;
            const ServerFrame sf = readFrame(cfd);
            if (sf.status == ReadStatus::Dead) break;
            if (sf.status == ReadStatus::Timeout) continue;
            respond(cfd, sf.frame);
        }
        {
            std::lock_guard<std::mutex> lk(mtx_);
            if (client_fd_ == cfd) client_fd_ = -1;
        }
        ::close(cfd);
    }

    void respond(int cfd, const desktop::I3Frame& f) {
        desktop::Json p;
        std::string err;
        desktop::Json::parse(f.payload, p, err);  // best effort

        std::uint32_t reply_type = 0;
        std::string reply;
        switch (f.type) {
            case 0:  // COMMAND: i3 answers with a one-element success array.
                if (!fail_command_.empty()) {
                    reply = "[{\"success\":false,\"error\":\"" + fail_command_ +
                            "\"}]";
                } else {
                    reply = "[{\"success\":true}]";
                }
                reply_type = 0;
                break;
            case 1:  // GET_WORKSPACES
                reply = workspaces_reply_;
                reply_type = 1;
                break;
            case 2:  // SUBSCRIBE: i3 answers {"success":true}, then streams events.
                saw_subscribe_ = true;
                reply = "{\"success\":true}";
                reply_type = 2;
                break;
            case 4:  // GET_TREE
                reply = tree_reply_;
                reply_type = 4;
                break;
            case 7:  // GET_VERSION
                if (stall_versions_) return;
                reply = version_reply_;
                reply_type = 7;
                break;
            default:
                return;
        }
        const std::vector<std::uint8_t> frame =
            desktop::encodeI3Frame(reply_type, reply);
        writeAll(cfd, frame.data(), frame.size());
    }

    template <class Pred>
    static bool waitUntil(Pred p, int timeout_ms) {
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(timeout_ms);
        while (std::chrono::steady_clock::now() < deadline) {
            if (p()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return p();
    }

    std::string path_;
    int listen_fd_ = -1;
    std::thread thread_;
    std::mutex mtx_;
    bool stop_flag_ = false;
    int client_fd_ = -1;
    std::string tree_reply_ = "{\"type\":\"root\",\"nodes\":[]}";
    std::string workspaces_reply_ = "[]";
    std::string version_reply_ =
        "{\"human\":\"4.25.1-fake\",\"variant\":\"default\",\"version\":\"4.25.1\"}";
    bool stall_versions_ = false;
    std::string fail_command_;
    std::atomic<int> connection_count_{0};
    std::atomic<bool> saw_subscribe_{false};
};

}  // namespace ddf