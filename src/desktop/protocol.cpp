// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

// Wire framing + envelope codec (see protocol.hpp).

#include "desktop/protocol.hpp"

#include <cstring>

namespace desktop {

namespace {

void putU32LE(std::vector<std::uint8_t>& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFF));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFF));
}

bool getU32LE(const std::uint8_t* p, std::uint32_t& v) {
    v = static_cast<std::uint32_t>(p[0]) |
        (static_cast<std::uint32_t>(p[1]) << 8) |
        (static_cast<std::uint32_t>(p[2]) << 16) |
        (static_cast<std::uint32_t>(p[3]) << 24);
    return true;
}

}  // namespace

std::vector<std::uint8_t> encodeFrame(const WireFrame& frame) {
    std::vector<std::uint8_t> out;
    out.reserve(8 + frame.metadata.size() + frame.binary.size());
    putU32LE(out, static_cast<std::uint32_t>(frame.metadata.size()));
    putU32LE(out, static_cast<std::uint32_t>(frame.binary.size()));
    out.insert(out.end(), frame.metadata.begin(), frame.metadata.end());
    out.insert(out.end(), frame.binary.begin(), frame.binary.end());
    return out;
}

bool FrameReader::feed(const std::uint8_t* data, std::size_t n) {
    if (failed_) return false;
    // Never grow beyond the largest legal frame + header; anything more is a
    // protocol violation and the caller drops the connection.
    const std::size_t cap = 8 + kMaxMetadataBytes + kMaxBinaryBytes;
    if (buf_.size() + n > cap) {
        failed_ = true;
        return false;
    }
    buf_.insert(buf_.end(), data, data + n);
    return true;
}

FrameStatus FrameReader::nextFrame(WireFrame& out, std::string& err) {
    if (failed_) {
        err = "reader failed";
        return FrameStatus::Error;
    }
    if (buf_.size() < 8) return FrameStatus::Incomplete;
    std::uint32_t meta_len = 0, bin_len = 0;
    getU32LE(buf_.data(), meta_len);
    getU32LE(buf_.data() + 4, bin_len);
    // Validate BEFORE allocating anything.
    if (meta_len > kMaxMetadataBytes) {
        failed_ = true;
        err = "metadata_length exceeds limit";
        return FrameStatus::Error;
    }
    if (bin_len > kMaxBinaryBytes) {
        failed_ = true;
        err = "binary_length exceeds limit";
        return FrameStatus::Error;
    }
    const std::size_t total = 8 + static_cast<std::size_t>(meta_len) + bin_len;
    if (buf_.size() < total) return FrameStatus::Incomplete;
    out.metadata.assign(reinterpret_cast<const char*>(buf_.data() + 8), meta_len);
    out.binary.assign(buf_.begin() + 8 + meta_len, buf_.begin() + total);
    buf_.erase(buf_.begin(), buf_.begin() + static_cast<std::ptrdiff_t>(total));
    return FrameStatus::Ok;
}

std::string encodeResponse(const ResponseEnvelope& resp) {
    Json::Object obj;
    obj["protocol_version"] = Json::integer(resp.protocol_version);
    obj["request_id"] = Json::string(resp.request_id);
    obj["ok"] = Json::boolean(resp.ok);
    obj["revision"] = Json::integer(static_cast<std::int64_t>(resp.revision));
    obj["data"] = resp.data.isObject() ? resp.data
                                       : Json::object(Json::Object{});
    if (resp.has_error) {
        Json::Object e;
        e["code"] = Json::string(resp.error.code);
        e["message"] = Json::string(resp.error.message);
        obj["error"] = Json::object(std::move(e));
    } else {
        obj["error"] = Json();
    }
    return Json::object(std::move(obj)).serialize();
}

bool parseRequest(const std::string& metadata, RequestEnvelope& out, std::string& err) {
    Json root;
    if (!Json::parse(metadata, root, err)) return false;
    if (!root.isObject()) { err = "request must be a JSON object"; return false; }

    if (!root.contains("protocol_version") || !root["protocol_version"].isNumber()) {
        err = "missing protocol_version";
        return false;
    }
    int version = static_cast<int>(root["protocol_version"].asNumber());
    if (version != kProtocolVersion) {
        err = "unsupported protocol_version " + std::to_string(version);
        return false;
    }
    if (!root.contains("request_id") || !root["request_id"].isString()) {
        err = "missing request_id";
        return false;
    }
    if (!root.contains("method") || !root["method"].isString()) {
        err = "missing method";
        return false;
    }
    out.protocol_version = version;
    out.request_id = root["request_id"].asString();
    out.method = root["method"].asString();
    if (root.contains("params") && root["params"].isObject()) {
        out.params = root["params"];
    } else {
        out.params = Json::object(Json::Object{});
    }
    err.clear();
    return true;
}

WireFrame buildResponseFrame(const ResponseEnvelope& resp) {
    WireFrame f;
    f.metadata = encodeResponse(resp);
    return f;
}

WireFrame buildErrorFrame(const std::string& request_id, ErrorCode code,
                          const std::string& message) {
    ResponseEnvelope resp;
    resp.ok = false;
    resp.request_id = request_id;
    resp.has_error = true;
    resp.error.code = errorCodeToString(code);
    resp.error.message = message;
    return buildResponseFrame(resp);
}

}  // namespace desktop