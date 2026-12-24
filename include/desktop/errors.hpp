// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

#pragma once
// Typed error results for the desktop subsystem (PLAN.md §4.1, §9.1).
//
// Ownership/contract: DesktopResult<T> is a small value; on failure it carries
// an ErrorCode plus a human-readable message. Wire code strings are the
// snake_case enum names below (see errorCodeToString / parseErrorCodeString).

#include <cstdint>
#include <string>
#include <utility>

namespace desktop {

enum class ErrorCode {
    Unavailable,          // runtime not installed / binary missing
    NotReady,             // session stack not READY yet
    ProtocolError,        // framing / envelope malformed or oversized
    InvalidRequest,       // well-formed but unknown or invalid method
    NotFound,             // target window / workspace not found
    StaleSession,         // revision/capture stale, re-observe required
    Disconnected,         // transport connection lost mid-flight
    Rejected,             // policy rejected the action
    Timeout,              // deadline expired before completion
    VerificationFailed,   // action dispatched but postcondition not met
    Requested,            // action accepted, still in flight (non-final)
    Restarted,            // session restarted; caller must re-observe
    Shutdown,             // daemon stopping
    Busy,                 // another action owns the desktop
    CommandFailed,        // remote command answered success=false (i3)
};

// Wire representation (stable strings, PLAN.md §9.1 typed errors).
inline const char* errorCodeToString(ErrorCode code) {
    switch (code) {
        case ErrorCode::Unavailable: return "unavailable";
        case ErrorCode::NotReady: return "not_ready";
        case ErrorCode::ProtocolError: return "protocol_error";
        case ErrorCode::InvalidRequest: return "invalid_request";
        case ErrorCode::NotFound: return "not_found";
        case ErrorCode::StaleSession: return "stale_session";
        case ErrorCode::Disconnected: return "disconnected";
        case ErrorCode::Rejected: return "rejected";
        case ErrorCode::Timeout: return "timeout";
        case ErrorCode::VerificationFailed: return "verification_failed";
        case ErrorCode::Requested: return "requested";
        case ErrorCode::Restarted: return "restarted";
        case ErrorCode::Shutdown: return "shutdown";
        case ErrorCode::Busy: return "busy";
        case ErrorCode::CommandFailed: return "command_failed";
    }
    return "unavailable";
}

inline bool parseErrorCodeString(const std::string& s, ErrorCode& out) {
    if (s == "unavailable") { out = ErrorCode::Unavailable; return true; }
    if (s == "not_ready") { out = ErrorCode::NotReady; return true; }
    if (s == "protocol_error") { out = ErrorCode::ProtocolError; return true; }
    if (s == "invalid_request") { out = ErrorCode::InvalidRequest; return true; }
    if (s == "not_found") { out = ErrorCode::NotFound; return true; }
    if (s == "stale_session") { out = ErrorCode::StaleSession; return true; }
    if (s == "disconnected") { out = ErrorCode::Disconnected; return true; }
    if (s == "rejected") { out = ErrorCode::Rejected; return true; }
    if (s == "timeout") { out = ErrorCode::Timeout; return true; }
    if (s == "verification_failed") { out = ErrorCode::VerificationFailed; return true; }
    if (s == "requested") { out = ErrorCode::Requested; return true; }
    if (s == "restarted") { out = ErrorCode::Restarted; return true; }
    if (s == "shutdown") { out = ErrorCode::Shutdown; return true; }
    if (s == "busy") { out = ErrorCode::Busy; return true; }
    if (s == "command_failed") { out = ErrorCode::CommandFailed; return true; }
    return false;
}

// Result carrier. Default-constructed instances are failures with code
// Unavailable; use makeOk / makeError.
template <class T>
class DesktopResult {
public:
    static DesktopResult makeOk(T value) {
        DesktopResult r;
        r.ok_ = true;
        r.value_ = std::move(value);
        return r;
    }
    static DesktopResult makeError(ErrorCode code, std::string message = "") {
        DesktopResult r;
        r.ok_ = false;
        r.code_ = code;
        r.message_ = std::move(message);
        return r;
    }

    bool isOk() const { return ok_; }
    explicit operator bool() const { return ok_; }
    T& value() { return value_; }
    const T& value() const { return value_; }
    ErrorCode code() const { return code_; }
    const std::string& message() const { return message_; }

    // Re-cast a FAILURE into a different value type, preserving code+message.
    // Only meaningful on failures (an ok result carries no error to propagate);
    // used when a helper's result type differs from the caller's, e.g.
    // DesktopResult<Json> -> DesktopResult<void>.
    template <class Dst>
    DesktopResult<Dst> errorAs() const {
        return DesktopResult<Dst>::makeError(code_, message_);
    }

private:
    DesktopResult() = default;
    bool ok_ = false;
    ErrorCode code_ = ErrorCode::Unavailable;
    std::string message_;
    T value_{};
};

template <>
class DesktopResult<void> {
public:
    static DesktopResult makeOk() {
        DesktopResult r;
        r.ok_ = true;
        return r;
    }
    static DesktopResult makeError(ErrorCode code, std::string message = "") {
        DesktopResult r;
        r.ok_ = false;
        r.code_ = code;
        r.message_ = std::move(message);
        return r;
    }

    bool isOk() const { return ok_; }
    explicit operator bool() const { return ok_; }
    ErrorCode code() const { return code_; }
    const std::string& message() const { return message_; }

    // Re-cast a FAILURE into a different value type, preserving code+message
    // (mirror of the non-void specialization's errorAs).
    template <class Dst>
    DesktopResult<Dst> errorAs() const {
        return DesktopResult<Dst>::makeError(code_, message_);
    }

private:
    DesktopResult() = default;
    bool ok_ = false;
    ErrorCode code_ = ErrorCode::Unavailable;
    std::string message_;
};

}  // namespace desktop