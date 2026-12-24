// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

// Protocol framing + envelope tests (PLAN.md §9.1).

#include <cstdint>
#include <string>
#include <vector>

#include <sys/socket.h>
#include <unistd.h>

#include "desktop/json.hpp"
#include "desktop/protocol.hpp"
#include "test_common.hpp"

using namespace desktop;

namespace {

// Roundtrip a frame through a real in-memory pipe (socketpair).
void testPipeRoundtrip() {
    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);

    WireFrame out;
    out.metadata = R"({"protocol_version":1,"request_id":"r1","method":"health"})";
    out.binary = {0x89, 0x50, 0x4E, 0x47};
    auto bytes = encodeFrame(out);

    ssize_t w = ::write(sv[1], bytes.data(), bytes.size());
    CHECK(w == static_cast<ssize_t>(bytes.size()));

    FrameReader reader;
    std::uint8_t buf[4096];
    WireFrame in;
    std::string err;
    FrameStatus st = FrameStatus::Incomplete;
    for (;;) {
        ssize_t n = ::read(sv[0], buf, sizeof(buf));
        CHECK(n > 0);
        if (n <= 0) break;
        CHECK(reader.feed(buf, static_cast<std::size_t>(n)));
        st = reader.nextFrame(in, err);
        if (st == FrameStatus::Ok) break;
        CHECK(st == FrameStatus::Incomplete);
    }
    CHECK(st == FrameStatus::Ok);
    CHECK(in.metadata == out.metadata);
    CHECK(in.binary == out.binary);
    ::close(sv[0]);
    ::close(sv[1]);
}

// Feed the same frame byte-by-byte; the reader must reassemble exactly.
void testByteByByteFeed() {
    WireFrame out;
    out.metadata = R"({"protocol_version":1,"request_id":"r2","method":"health"})";
    auto bytes = encodeFrame(out);

    FrameReader reader;
    WireFrame in;
    std::string err;
    FrameStatus st = FrameStatus::Incomplete;
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        CHECK(reader.feed(&bytes[i], 1));
        st = reader.nextFrame(in, err);
        if (i + 1 < bytes.size()) CHECK(st == FrameStatus::Incomplete);
    }
    CHECK(st == FrameStatus::Ok);
    CHECK(in.metadata == out.metadata);
    CHECK(in.binary.empty());
}

void testMetadataTooLargeRejected() {
    // Header claiming metadata_length > 1 MiB must be rejected BEFORE any
    // allocation: no need to feed the claimed payload.
    FrameReader reader;
    std::uint8_t header[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    std::uint32_t huge = static_cast<std::uint32_t>(kMaxMetadataBytes) + 1;
    header[0] = huge & 0xFF;
    header[1] = (huge >> 8) & 0xFF;
    header[2] = (huge >> 16) & 0xFF;
    header[3] = (huge >> 24) & 0xFF;
    CHECK(reader.feed(header, 8));
    WireFrame out;
    std::string err;
    FrameStatus st = reader.nextFrame(out, err);
    CHECK(st == FrameStatus::Error);
    CHECK(reader.failed());
    CHECK(!err.empty());
}

void testBinaryTooLargeRejected() {
    FrameReader reader;
    std::uint8_t header[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    std::uint32_t huge = static_cast<std::uint32_t>(kMaxBinaryBytes) + 1;
    header[4] = huge & 0xFF;
    header[5] = (huge >> 8) & 0xFF;
    header[6] = (huge >> 16) & 0xFF;
    header[7] = (huge >> 24) & 0xFF;
    CHECK(reader.feed(header, 8));
    WireFrame out;
    std::string err;
    FrameStatus st = reader.nextFrame(out, err);
    CHECK(st == FrameStatus::Error);
    CHECK(reader.failed());
}

void testTruncatedFrameRejected() {
    WireFrame out;
    out.metadata = "{\"a\":1}";
    auto bytes = encodeFrame(out);
    // Feed everything except the last byte -> never a complete frame.
    FrameReader reader;
    CHECK(reader.feed(bytes.data(), bytes.size() - 1));
    WireFrame in;
    std::string err;
    CHECK(reader.nextFrame(in, err) == FrameStatus::Incomplete);
    // Feed the rest -> complete.
    CHECK(reader.feed(bytes.data() + bytes.size() - 1, 1));
    CHECK(reader.nextFrame(in, err) == FrameStatus::Ok);
    CHECK(in.metadata == out.metadata);
}

void testEnvelopeOkRoundtrip() {
    ResponseEnvelope resp;
    resp.request_id = "abc-123";
    resp.ok = true;
    resp.revision = 184;
    Json::Object data;
    data["health"] = Json::string("READY");
    resp.data = Json::object(std::move(data));

    std::string text = encodeResponse(resp);
    Json root;
    std::string err;
    CHECK(Json::parse(text, root, err));
    CHECK(err.empty());
    CHECK(root.isObject());
    CHECK(root["protocol_version"].isInteger());
    CHECK_EQ(root["protocol_version"].asInteger(), 1);
    CHECK(root["request_id"].isString());
    CHECK(root["request_id"].asString() == "abc-123");
    CHECK(root["ok"].isBool());
    CHECK(root["ok"].asBool());
    CHECK_EQ(root["revision"].asInteger(), 184);
    CHECK(root["data"].isObject());
    CHECK(root["data"]["health"].asString() == "READY");
    CHECK(root["error"].isNull());
}

void testEnvelopeErrorRoundtrip() {
    ResponseEnvelope resp;
    resp.request_id = "err-1";
    resp.ok = false;
    resp.has_error = true;
    resp.error.code = errorCodeToString(ErrorCode::StaleSession);
    resp.error.message = "capture too old";

    std::string text = encodeResponse(resp);
    Json root;
    std::string err;
    CHECK(Json::parse(text, root, err));
    CHECK(!root["ok"].asBool());
    CHECK(root["error"].isObject());
    CHECK(root["error"]["code"].asString() == "stale_session");
    CHECK(root["error"]["message"].asString() == "capture too old");

    ErrorCode parsed;
    CHECK(parseErrorCodeString(root["error"]["code"].asString(), parsed));
    CHECK(parsed == ErrorCode::StaleSession);
}

void testRequestParseAndVersionReject() {
    RequestEnvelope req;
    std::string err;
    CHECK(parseRequest(
        R"({"protocol_version":1,"request_id":"q1","method":"health","params":{}})",
        req, err));
    CHECK(err.empty());
    CHECK(req.request_id == "q1");
    CHECK(req.method == "health");

    // Unknown protocol version rejected.
    CHECK(!parseRequest(
        R"({"protocol_version":2,"request_id":"q2","method":"health"})", req, err));
    CHECK(!err.empty());

    // Missing fields rejected.
    CHECK(!parseRequest(R"({"protocol_version":1})", req, err));
    CHECK(!parseRequest(R"({"protocol_version":1,"request_id":"x"})", req, err));
    // Malformed JSON rejected.
    CHECK(!parseRequest("{not json", req, err));
}

void testBuildErrorFrame() {
    WireFrame f = buildErrorFrame("rid", ErrorCode::Busy, "one action at a time");
    Json root;
    std::string err;
    CHECK(Json::parse(f.metadata, root, err));
    CHECK(root["request_id"].asString() == "rid");
    CHECK(!root["ok"].asBool());
    CHECK(root["error"]["code"].asString() == "busy");
    CHECK(f.binary.empty());
}

}  // namespace

int main() {
    testPipeRoundtrip();
    testByteByByteFeed();
    testMetadataTooLargeRejected();
    testBinaryTooLargeRejected();
    testTruncatedFrameRejected();
    testEnvelopeOkRoundtrip();
    testEnvelopeErrorRoundtrip();
    testRequestParseAndVersionReject();
    testBuildErrorFrame();
    return ddtest::finish("desktop_protocol");
}