// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

// DesktopServer implementation (see server.hpp, PLAN.md §9).
//
// Single-threaded poll() loop, one outstanding action, bounded I/O.

#include "desktop/server.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>

#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace desktop {

namespace {

int64_t nowMs() {
    struct timespec ts;
    ::clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

// Largest frame we will ever read: header + both limits.
constexpr std::size_t kMaxFrameBytes = 8 + kMaxMetadataBytes + kMaxBinaryBytes;

}  // namespace

DesktopServer::DesktopServer(SessionSupervisor& supervisor, ServerConfig cfg)
    : supervisor_(supervisor), cfg_(std::move(cfg)) {}

DesktopServer::~DesktopServer() {
    stop();
}

DesktopResult<void> DesktopServer::start() {
    if (fd_ >= 0) return DesktopResult<void>::makeOk();
    int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        return DesktopResult<void>::makeError(ErrorCode::Unavailable,
                                              std::string("socket: ") + std::strerror(errno));
    }
    struct sockaddr_un addr {};
    addr.sun_family = AF_UNIX;
    if (cfg_.socket_path.size() >= sizeof(addr.sun_path)) {
        ::close(fd);
        return DesktopResult<void>::makeError(ErrorCode::InvalidRequest,
                                              "socket path too long");
    }
    std::strncpy(addr.sun_path, cfg_.socket_path.c_str(), sizeof(addr.sun_path) - 1);

    // Unlink stale socket, then bind.
    ::unlink(cfg_.socket_path.c_str());
    if (::bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0) {
        int e = errno;
        ::close(fd);
        return DesktopResult<void>::makeError(ErrorCode::Unavailable,
                                              std::string("bind: ") + std::strerror(e));
    }
    if (::listen(fd, 4) != 0) {
        int e = errno;
        ::close(fd);
        ::unlink(cfg_.socket_path.c_str());
        return DesktopResult<void>::makeError(ErrorCode::Unavailable,
                                              std::string("listen: ") + std::strerror(e));
    }
    ::chmod(cfg_.socket_path.c_str(), 0600);
    ::fcntl(fd, F_SETFL, O_NONBLOCK);
    fd_ = fd;
    return DesktopResult<void>::makeOk();
}

void DesktopServer::stop() {
    if (client_fd_ >= 0) {
        ::close(client_fd_);
        client_fd_ = -1;
    }
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
    if (!cfg_.socket_path.empty()) ::unlink(cfg_.socket_path.c_str());
}

void DesktopServer::acceptIfPossible() {
    if (fd_ < 0) return;
    int cfd = ::accept(fd_, nullptr, nullptr);
    if (cfd < 0) return;  // EAGAIN or transient
    if (client_fd_ >= 0) {
        // Exactly one outstanding action: refuse concurrent connections.
        ::close(cfd);
        return;
    }
    ::fcntl(cfd, F_SETFL, O_NONBLOCK);
    client_fd_ = cfd;
    reader_ = FrameReader();
    out_buf_.clear();
    out_pos_ = 0;
    deadline_ms_ = nowMs() + cfg_.request_timeout_ms;
}

void DesktopServer::processFrame(const WireFrame& frame) {
    RequestEnvelope req;
    std::string err;
    WireFrame resp_frame;
    if (!parseRequest(frame.metadata, req, err)) {
        resp_frame = buildErrorFrame("", ErrorCode::ProtocolError, err);
    } else if (req.method.compare(0, 8, "desktop_") == 0) {
        // §11 native-tool surface: route to the installed handler. It owns
        // validation (tool_schema) and may attach a binary payload to
        // resp_frame (desktop_snapshot -> PNG).
        if (!handler_) {
            resp_frame = buildErrorFrame(req.request_id, ErrorCode::NotReady,
                                         "no native tool handler installed");
        } else {
            const DesktopResult<Json> r = handler_(req, resp_frame);
            if (r.isOk()) {
                ResponseEnvelope env;
                env.request_id = req.request_id;
                env.ok = true;
                env.data = r.value();
                if (env.data.isObject() && env.data.contains("revision") &&
                    env.data["revision"].isNumber()) {
                    env.revision = static_cast<std::uint64_t>(
                        env.data["revision"].asInteger());
                }
                resp_frame.metadata = encodeResponse(env);
            } else {
                resp_frame = buildErrorFrame(req.request_id, r.code(), r.message());
            }
        }
    } else if (req.method == "health") {
        ResponseEnvelope resp;
        resp.request_id = req.request_id;
        resp.ok = true;
        resp.revision = 0;
        Json::Object data;
        data["health"] = Json::string(healthStateToString(supervisor_.health()));
        data["display"] = Json::integer(supervisor_.display());
        data["restarts"] = Json::integer(supervisor_.restartCount());
        resp.data = Json::object(std::move(data));
        resp_frame = buildResponseFrame(resp);
    } else {
        // Only `health` is implemented at this stage.
        resp_frame = buildErrorFrame(req.request_id, ErrorCode::InvalidRequest,
                                     "unknown method: " + req.method);
    }
    out_buf_ = encodeFrame(resp_frame);
    out_pos_ = 0;
}

void DesktopServer::setHandler(FrameHandler handler) {
    handler_ = std::move(handler);
}

bool DesktopServer::writeResponse(const WireFrame& frame) {
    // Bounded write with deadline; returns true when the frame is fully sent.
    std::vector<std::uint8_t> bytes = encodeFrame(frame);
    if (out_buf_.empty()) {
        out_buf_ = std::move(bytes);
        out_pos_ = 0;
    }
    while (out_pos_ < out_buf_.size()) {
        if (nowMs() > deadline_ms_) return false;  // timeout, caller closes
        ssize_t n = ::write(client_fd_, out_buf_.data() + out_pos_,
                            out_buf_.size() - out_pos_);
        if (n > 0) {
            out_pos_ += static_cast<std::size_t>(n);
            continue;
        }
        if (n < 0 && errno == EAGAIN) {
            struct pollfd pfd { client_fd_, POLLOUT, 0 };
            int pr = ::poll(&pfd, 1, 50);
            if (pr <= 0) return false;
            continue;
        }
        return false;  // hard error
    }
    return true;
}

void DesktopServer::handleClientReadable() {
    if (client_fd_ < 0) return;
    if (nowMs() > deadline_ms_) {
        ::close(client_fd_);
        client_fd_ = -1;
        return;
    }
    for (;;) {
        std::uint8_t chunk[16384];
        ssize_t n = ::read(client_fd_, chunk, sizeof(chunk));
        if (n > 0) {
            if (!reader_.feed(chunk, static_cast<std::size_t>(n)) || reader_.failed()) {
                // Oversized/garbage: answer with a protocol error and drop.
                writeResponse(buildErrorFrame("", ErrorCode::ProtocolError,
                                              "frame exceeds limits"));
                ::close(client_fd_);
                client_fd_ = -1;
                return;
            }
            WireFrame frame;
            std::string err;
            FrameStatus st = reader_.nextFrame(frame, err);
            if (st == FrameStatus::Ok) {
                processFrame(frame);  // stages the response in out_buf_
                while (out_pos_ < out_buf_.size()) {
                    if (nowMs() > deadline_ms_) {
                        ::close(client_fd_);
                        client_fd_ = -1;
                        return;
                    }
                    ssize_t w = ::write(client_fd_, out_buf_.data() + out_pos_,
                                        out_buf_.size() - out_pos_);
                    if (w > 0) { out_pos_ += static_cast<std::size_t>(w); continue; }
                    if (w < 0 && errno == EAGAIN) {
                        struct pollfd pfd { client_fd_, POLLOUT, 0 };
                        if (::poll(&pfd, 1, 50) <= 0) {
                            ::close(client_fd_);
                            client_fd_ = -1;
                            return;
                        }
                        continue;
                    }
                    ::close(client_fd_);
                    client_fd_ = -1;
                    return;
                }
                // Response fully written: close the connection (one request
                // per connection keeps the single-action invariant simple).
                ::close(client_fd_);
                client_fd_ = -1;
                out_buf_.clear();
                out_pos_ = 0;
                return;
            }
            if (st == FrameStatus::Error) {
                writeResponse(buildErrorFrame("", ErrorCode::ProtocolError, err));
                ::close(client_fd_);
                client_fd_ = -1;
                return;
            }
            continue;  // Incomplete: read more
        }
        if (n == 0) {
            // Peer closed before a complete frame arrived.
            ::close(client_fd_);
            client_fd_ = -1;
            return;
        }
        if (errno == EAGAIN) return;  // wait for more data
        ::close(client_fd_);
        client_fd_ = -1;
        return;
    }
}

void DesktopServer::tick(int poll_ms) {
    struct pollfd pfds[2];
    int nfds = 0;
    if (fd_ >= 0) {
        pfds[nfds].fd = fd_;
        pfds[nfds].events = POLLIN;
        pfds[nfds].revents = 0;
        ++nfds;
    }
    if (client_fd_ >= 0) {
        pfds[nfds].fd = client_fd_;
        pfds[nfds].events = POLLOUT;
        if (out_pos_ < out_buf_.size()) pfds[nfds - (fd_ >= 0 ? 1 : 0)].events |= POLLOUT;
        pfds[nfds].events = POLLIN | POLLOUT;
        pfds[nfds].revents = 0;
        ++nfds;
    }
    if (nfds == 0) return;
    int pr = ::poll(pfds, static_cast<nfds_t>(nfds), poll_ms);
    if (pr <= 0) return;
    int idx = 0;
    if (fd_ >= 0) {
        if (pfds[0].revents & POLLIN) acceptIfPossible();
        idx = 1;
    }
    if (client_fd_ >= 0 && idx < nfds) {
        if (pfds[idx].revents & (POLLIN | POLLOUT | POLLERR | POLLHUP)) {
            handleClientReadable();
        }
    }
    // Deadline enforcement even when idle-readable.
    if (client_fd_ >= 0 && nowMs() > deadline_ms_) {
        ::close(client_fd_);
        client_fd_ = -1;
    }
}

}  // namespace desktop