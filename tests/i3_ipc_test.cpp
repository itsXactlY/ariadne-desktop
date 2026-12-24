// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

// I3IpcClient end-to-end test against an in-test FakeI3Server (PLAN.md §5).
//
// The fake server is a thread-backed UDS server speaking the REAL i3 IPC
// protocol (COMMAND/GET_WORKSPACES/SUBSCRIBE/GET_TREE/GET_VERSION), with
// scripted replies and injectable events; it lives in tests/test_i3_fake.hpp
// for reuse by other tests. Pure std::thread + POSIX sockets, no X11.

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "desktop/i3_ipc.hpp"
#include "desktop/json.hpp"
#include "test_common.hpp"
#include "test_i3_fake.hpp"

using namespace desktop;
using namespace ddf;

namespace {

// --- Unit-level protocol tests ----------------------------------------------

void testEncodeFrame() {
    const std::vector<std::uint8_t> f = encodeI3Frame(7, "hi");
    CHECK_EQ(f.size(), 16u);
    CHECK(f[0] == 'i');
    CHECK(f[1] == '3');
    CHECK(f[2] == '-');
    CHECK(f[3] == 'i');
    CHECK(f[4] == 'p');
    CHECK(f[5] == 'c');
    CHECK_EQ(f[6], 2);   // length LE: 2,0,0,0
    CHECK_EQ(f[7], 0);
    CHECK_EQ(f[8], 0);
    CHECK_EQ(f[9], 0);
    CHECK_EQ(f[10], 7);  // type LE: 7,0,0,0
    CHECK_EQ(f[11], 0);
    CHECK_EQ(f[12], 0);
    CHECK_EQ(f[13], 0);
    CHECK(f[14] == 'h');
    CHECK(f[15] == 'i');
}

void testFrameReader() {
    // Complete frame.
    {
        I3FrameReader r;
        const std::vector<std::uint8_t> f = encodeI3Frame(3, "{\"a\":1}");
        CHECK(r.feed(f.data(), f.size()));
        I3Frame out;
        std::string err;
        CHECK(r.nextFrame(out, err));
        CHECK_EQ(out.type, 3u);
        CHECK(out.payload == "{\"a\":1}");
        CHECK(!r.failed());
        CHECK_EQ(r.buffered(), 0u);
    }
    // Partial feed: one read is NOT one message (PLAN.md §5).
    {
        I3FrameReader r;
        const std::vector<std::uint8_t> f = encodeI3Frame(1, "payload!");
        r.feed(f.data(), 10);
        I3Frame out;
        std::string err;
        CHECK(!r.nextFrame(out, err));
        CHECK(!r.failed());  // incomplete is not failure
        CHECK_EQ(r.buffered(), 10u);
        r.feed(f.data() + 10, f.size() - 10);
        CHECK(r.nextFrame(out, err));
        CHECK_EQ(out.type, 1u);
        CHECK(out.payload == "payload!");
    }
    // Two frames arriving together in one buffer.
    {
        I3FrameReader r;
        const std::vector<std::uint8_t> a = encodeI3Frame(2, "aa");
        const std::vector<std::uint8_t> b = encodeI3Frame(5, "bbbbb");
        std::vector<std::uint8_t> both = a;
        both.insert(both.end(), b.begin(), b.end());
        r.feed(both.data(), both.size());
        I3Frame out;
        std::string err;
        CHECK(r.nextFrame(out, err));
        CHECK_EQ(out.type, 2u);
        CHECK(r.nextFrame(out, err));
        CHECK_EQ(out.type, 5u);
        CHECK(out.payload == "bbbbb");
        CHECK(!r.nextFrame(out, err));
    }
    // Bad magic: sticky failure.
    {
        I3FrameReader r;
        const char junk[] = "not-i3-ipc-and-not-even-a-header!!";
        r.feed(reinterpret_cast<const std::uint8_t*>(junk),
               sizeof(junk) - 1);
        I3Frame out;
        std::string err;
        CHECK(!r.nextFrame(out, err));
        CHECK(r.failed());
        CHECK(!r.nextFrame(out, err));  // stays failed
    }
    // Oversized length rejected before allocation.
    {
        I3FrameReader r;
        std::vector<std::uint8_t> f = encodeI3Frame(0, "");
        f[4] = 0xff; f[5] = 0xff; f[6] = 0xff; f[7] = 0x7f;  // ~2 GiB
        r.feed(f.data(), f.size());
        I3Frame out;
        std::string err;
        CHECK(!r.nextFrame(out, err));
        CHECK(r.failed());
    }
}

void testParseEvent() {
    I3Event ev;
    std::string err;
    CHECK(parseI3Event(3, "{\"change\":1,\"container\":{\"id\":42}}", ev, err));
    CHECK(ev.type == I3EventType::Window);
    CHECK_EQ(ev.change, 1);
    CHECK(ev.payload.isObject());
    CHECK(ev.payload.contains("container"));

    CHECK(!parseI3Event(3, "{not json", ev, err));
    CHECK(!err.empty());
    CHECK(!parseI3Event(0, "[1,2]", ev, err));  // not an object
}

// --- End-to-end against the fake server --------------------------------------

void testEndToEnd(const std::string& scratch) {
    const std::string sock = scratch + "/i3.sock";
    FakeI3Server server;
    CHECK(server.start(sock));
    server.setTreeReply(
        "{\"type\":\"root\",\"nodes\":[{\"name\":\"1: main\",\"type\":\"con\"}]}");
    server.setWorkspacesReply("[{\"name\":\"1: main\"},{\"name\":\"2: web\"}]");

    I3IpcClient client;
    auto rc = client.connect(sock, 1000);
    CHECK(rc.isOk());
    CHECK(client.connected());
    CHECK(!client.subscribed());

    // GET_TREE (type 4) round trip (pre-subscribe phase).
    auto tree = client.getTree(1000);
    CHECK(tree.isOk());
    CHECK(tree.value().isObject());
    CHECK(tree.value().contains("nodes"));
    CHECK(tree.value()["type"].isString());
    CHECK(tree.value()["type"].asString() == "root");

    // GET_WORKSPACES (type 1) round trip.
    auto ws = client.getWorkspaces(1000);
    CHECK(ws.isOk());
    CHECK(ws.value().isArray());
    CHECK_EQ(ws.value().asArray().size(), 2u);

    // GET_VERSION (type 7) round trip — the liveness probe real i3 answers.
    auto ver = client.version(1000);
    CHECK(ver.isOk());
    CHECK(ver.value().contains("version"));

    // COMMAND (type 0): payload is the RAW command string (i3 4.25.1 feeds
    // payload bytes verbatim into parse_command()); the success array is
    // accepted as OK.
    auto ok = client.command("[id=\"0x600001\"] focus", 1000);
    CHECK(ok.isOk());

    // COMMAND failure: i3 answers [{"success":false,"error":"..."}] — must
    // surface as CommandFailed, not be silently ignored.
    server.failCommand("focus: no such window");
    auto bad = client.command("[id=\"0xdeadbeef\"] focus", 1000);
    CHECK(!bad.isOk());
    CHECK(bad.code() == ErrorCode::CommandFailed);

    // Subscribe: i3 replies {"success":true}; the client consumes it.
    auto sub = client.subscribe({I3EventType::Workspace, I3EventType::Window},
                                1000);
    CHECK(sub.isOk());
    CHECK(client.subscribed());
    CHECK(server.waitSubscribe(true));

    // Single injected event via pump.
    CHECK(server.injectEvent(3, "{\"change\":1,\"container\":{\"id\":42}}"));
    std::vector<I3Event> events;
    CHECK(client.pump(events, 500));
    CHECK_EQ(events.size(), 1u);
    if (events.size() == 1) {
        CHECK(events[0].type == I3EventType::Window);
        CHECK_EQ(events[0].change, 1);
    }

    // Multiple events arriving together in one pump.
    CHECK(server.injectEvent(3, "{\"change\":0,\"container\":{\"id\":43}}"));
    CHECK(server.injectEvent(0, "{\"change\":1,\"name\":\"2: web\"}"));
    events.clear();
    CHECK(client.pump(events, 500));
    CHECK_EQ(events.size(), 2u);
    if (events.size() == 2) {
        CHECK(events[0].type == I3EventType::Window);
        CHECK_EQ(events[0].change, 0);
        CHECK(events[1].type == I3EventType::Workspace);
    }

    // poll_ms<=0 is a pure drain: nothing pending, no failure.
    events.clear();
    CHECK(client.pump(events, 0));
    CHECK_EQ(events.size(), 0u);

    // i3 has no UNSUBSCRIBE: the only way to end the stream is to close the
    // socket. disconnect() clears the flag.
    client.disconnect();
    CHECK(!client.subscribed());

    // Connection loss detection: reconnect, subscribe, then lose it.
    CHECK(client.connect(sock, 1000).isOk());
    CHECK(client.subscribe({I3EventType::Window}, 1000).isOk());
    server.closeClient();
    events.clear();
    CHECK(!client.pump(events, 500));
    CHECK(!client.connected());
    CHECK(!client.subscribed());
    CHECK(!client.pump(events, 0));  // not connected -> false

    // Reconnect: subscriptions do NOT survive; the caller must re-subscribe
    // (the client never silently duplicates them).
    CHECK(client.connect(sock, 1000).isOk());
    CHECK(client.connected());
    CHECK(!client.subscribed());
    CHECK(client.subscribe({I3EventType::Window}, 1000).isOk());
    CHECK(server.waitConnections(3));
    CHECK(server.injectEvent(3, "{\"change\":1,\"container\":{\"id\":99}}"));
    events.clear();
    CHECK(client.pump(events, 500));
    CHECK_EQ(events.size(), 1u);
    if (events.size() == 1) CHECK_EQ(events[0].change, 1);

    client.disconnect();
    CHECK(!client.connected());
    server.stop();
}

void testVersionTimeout(const std::string& scratch) {
    // A bare listener that never replies: connect succeeds via the backlog,
    // a GET_VERSION request must return Timeout.
    const std::string path = scratch + "/silent.sock";
    ::unlink(path.c_str());
    const int lfd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    CHECK(lfd >= 0);
    struct sockaddr_un addr {};
    addr.sun_family = AF_UNIX;
    std::strncpy(addr.sun_path, path.c_str(), sizeof(addr.sun_path) - 1);
    CHECK(::bind(lfd, reinterpret_cast<struct sockaddr*>(&addr),
                 sizeof(addr)) == 0);
    CHECK(::listen(lfd, 2) == 0);

    I3IpcClient client;
    CHECK(client.connect(path, 500).isOk());
    auto r = client.version(150);
    CHECK(!r.isOk());
    CHECK(r.code() == ErrorCode::Timeout);
    client.disconnect();

    ::close(lfd);
    ::unlink(path.c_str());
}

void testConnectFailure(const std::string& scratch) {
    I3IpcClient client;
    auto r = client.connect(scratch + "/does-not-exist.sock", 200);
    CHECK(!r.isOk());
    CHECK(r.code() == ErrorCode::NotReady);
    CHECK(!client.connected());
}

}  // namespace

int main() {
    const std::string scratch = ddtest::scratchDir("i3_ipc");

    testEncodeFrame();
    testFrameReader();
    testParseEvent();
    testEndToEnd(scratch);
    testVersionTimeout(scratch);
    testConnectFailure(scratch);

    return ddtest::finish("i3_ipc");
}