// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

#pragma once
// Wire protocol for the desktopd control API (PLAN.md §9.1).
//
// Framing (all integers uint32 LITTLE-endian, network byte order fixed):
//   uint32 metadata_length | uint32 binary_length | metadata JSON | binary payload
// Limits: control JSON 1 MiB, binary payload 8 MiB. All lengths are validated
// BEFORE any allocation. Reads are bounded and resumable: FrameReader never
// assumes one read() delivers one frame.
//
// Envelope JSON (both directions):
//   {protocol_version:1, request_id:string, ok:bool, revision:uint64,
//    data:object, error:null|{code:string,message:string}}
// Requests carry {protocol_version, request_id, method, params} instead of
// ok/revision/data/error.

#include <cstdint>
#include <string>
#include <vector>

#include "desktop/errors.hpp"
#include "desktop/json.hpp"

namespace desktop {

constexpr int kProtocolVersion = 1;
constexpr std::size_t kMaxMetadataBytes = 1u << 20;  // 1 MiB control JSON
constexpr std::size_t kMaxBinaryBytes = 8u << 20;    // 8 MiB screenshot payload

struct WireFrame {
    std::string metadata;                  // JSON envelope text
    std::vector<std::uint8_t> binary;      // optional attachment (may be empty)
};

// Encode one frame (header + metadata + binary).
std::vector<std::uint8_t> encodeFrame(const WireFrame& frame);

enum class FrameStatus { Incomplete, Ok, Error };

// Bounded, resumable frame reassembler. Feed arbitrary chunks; ask for frames.
// Oversized length fields are rejected before allocation (sticky Error).
class FrameReader {
public:
    // Append received bytes. Returns false if the buffer exceeded the
    // largest legal frame (protocol violation -> caller drops connection).
    bool feed(const std::uint8_t* data, std::size_t n);

    // Try to extract the next complete frame. On Ok, out is filled and the
    // consumed bytes are discarded. On Error, err explains and failed() is
    // sticky (caller should drop the connection).
    FrameStatus nextFrame(WireFrame& out, std::string& err);

    bool failed() const { return failed_; }
    std::size_t buffered() const { return buf_.size(); }

private:
    std::vector<std::uint8_t> buf_;
    bool failed_ = false;
};

struct ProtocolErrorInfo {
    std::string code;       // errorCodeToString() value
    std::string message;
};

struct ResponseEnvelope {
    int protocol_version = kProtocolVersion;
    std::string request_id;
    bool ok = true;
    std::uint64_t revision = 0;
    Json data = Json::object(Json::Object{});
    bool has_error = false;
    ProtocolErrorInfo error;
};

struct RequestEnvelope {
    int protocol_version = kProtocolVersion;
    std::string request_id;
    std::string method;
    Json params = Json::object(Json::Object{});
};

// Serialize a response envelope to metadata JSON text.
std::string encodeResponse(const ResponseEnvelope& resp);

// Parse a request envelope from metadata JSON text. Fills err on failure.
// Rejects unknown protocol_version and malformed shapes with err set.
bool parseRequest(const std::string& metadata, RequestEnvelope& out, std::string& err);

// Convenience: build a complete response WireFrame (metadata + no binary).
WireFrame buildResponseFrame(const ResponseEnvelope& resp);

// Build an error-only response frame helper.
WireFrame buildErrorFrame(const std::string& request_id, ErrorCode code,
                          const std::string& message);

}  // namespace desktop