// cli.cpp — desktop-cli: the castle's inventory clerk.
//
// The daemon exposes its whole surface over one UDS (deployment/config/
// desktopd.socket); before this binary that surface was only reachable from
// the Ariadne host via the python harness. desktop-cli makes observation and
// control part of the image's own inventory: anything inside the pod (or the
// host, given the socket) can SEE and DRIVE the desktop with one command.
//
//   desktop-cli status                     # full inventory: windows, geometry, floating
//   desktop-cli snapshot [FILE]            # PNG of the root window (FILE or stdout)
//   desktop-cli launch APP_ID              # from the app catalog, daemon-fixed argv
//   desktop-cli focus --id N | --title STR
//   desktop-cli type TEXT [--secret]
//   desktop-cli key K1,K2[,K3]             # keysym chord, e.g. ctrl,shift,t
//   desktop-cli close --id N | --title STR
//   desktop-cli wait --title STR [--gone] [MS]
//   desktop-cli clipboard-set TEXT
//
// Socket: $DESKTOPD_SOCKET or /run/ariadne/desktop.sock.
// Exit codes: 0 ok, 1 error, 2 usage.

#include "desktop/client.hpp"
#include "desktop/json.hpp"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using desktop::Json;
using desktop::DesktopResult;
using desktop::DesktopClient;

namespace {

std::string socketPath() {
    const char* env = std::getenv("DESKTOPD_SOCKET");
    return (env != nullptr && *env != '\0') ? env : "/run/ariadne/desktop.sock";
}

// Build a request body {method, params} and send it; return the response.
DesktopResult<Json> call(desktop::DesktopClient& c, const char* method,
                         Json::Object params) {
    Json body = Json::object({
        {"method", Json::string(method)},
        {"params", Json::object(std::move(params))},
    });
    return c.call(body, 10000, nullptr);
}

// Print a response; binary channel stays separate (snapshot writes PNG).
int report(const DesktopResult<Json>& r) {
    if (!r.isOk()) {
        std::cerr << "error: " << r.message() << "\n";
        return 1;
    }
    std::cout << r.value().serialize() << "\n";
    return 0;
}

int usage() {
    std::cerr <<
        "usage: desktop-cli <verb> [args]\n"
        "  status                          full desktop inventory\n"
        "  snapshot [FILE]                 PNG of root window (default: stdout)\n"
        "  launch APP_ID                   launch catalog app (fixed argv, no shell)\n"
        "  focus --id N | --title STR      focus a window\n"
        "  type TEXT [--secret]            type UTF-8 into focused window\n"
        "  key K1,K2[,K3]                  send keysym chord (e.g. ctrl,s)\n"
        "  close --id N | --title STR      close a window politely\n"
        "  wait --title STR [--gone] [MS]  wait for window present/gone\n"
        "  clipboard-set TEXT              own CLIPBOARD/PRIMARY with text\n";
    return 2;
}

// --id N | --title STR -> params for resolveTarget verbs.
bool targetArgs(const std::vector<std::string>& args, size_t i,
                Json::Object& out) {
    if (i + 1 < args.size() && args[i] == "--id") {
        out["window_id"] = Json::integer(std::strtoll(args[i + 1].c_str(), nullptr, 10));
        return true;
    }
    if (i + 1 < args.size() && args[i] == "--title") {
        out["title"] = Json::string(args[i + 1]);
        return true;
    }
    std::cerr << "error: expected --id N or --title STR\n";
    return false;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) return usage();
    const std::string verb = argv[1];
    std::vector<std::string> args(argv + 2, argv + argc);

    DesktopClient client;
    {
        const auto opened = client.open(socketPath());
        if (!opened.isOk()) {
            std::cerr << "error: cannot reach daemon at " << socketPath()
                      << ": " << opened.message() << "\n";
            return 1;
        }
    }

    if (verb == "status") {
        return report(call(client, "desktop_status", {}));
    }

    if (verb == "snapshot") {
        // The snapshot reply rides the frame's binary channel, not the JSON
        // body, so this verb cannot go through the generic call() helper.
        std::vector<std::uint8_t> png;
        Json body = Json::object({
            {"method", Json::string("desktop_snapshot")},
            {"params", Json::object({})},
        });
        auto r = client.call(body, 10000, &png);
        if (!r.isOk()) {
            std::cerr << "error: " << r.message() << "\n";
            return 1;
        }
        if (!args.empty()) {
            std::ofstream out(args[0], std::ios::binary);
            if (!out) {
                std::cerr << "error: cannot write " << args[0] << "\n";
                return 1;
            }
            out.write(reinterpret_cast<const char*>(png.data()),
                      static_cast<std::streamsize>(png.size()));
            std::cout << "wrote " << png.size() << " bytes to " << args[0] << "\n";
        } else {
            std::cout.write(reinterpret_cast<const char*>(png.data()),
                            static_cast<std::streamsize>(png.size()));
        }
        return 0;
    }

    if (verb == "launch") {
        if (args.empty()) {
            std::cerr << "error: launch requires APP_ID\n";
            return 2;
        }
        return report(call(client, "desktop_launch",
                           Json::Object{{"app_id", Json::string(args[0])}}));
    }

    if (verb == "focus" || verb == "close") {
        Json::Object params;
        if (!targetArgs(args, 0, params)) return 2;
        return report(call(client, verb == "focus" ? "desktop_focus" : "desktop_close",
                           std::move(params)));
    }

    if (verb == "type") {
        if (args.empty()) {
            std::cerr << "error: type requires TEXT\n";
            return 2;
        }
        Json::Object params{{"text", Json::string(args[0])}};
        if (args.size() > 1 && args[1] == "--secret") params["secret"] = Json::boolean(true);
        return report(call(client, "desktop_type", std::move(params)));
    }

    if (verb == "key") {
        if (args.empty()) {
            std::cerr << "error: key requires K1,K2[,K3]\n";
            return 2;
        }
        Json::Array keys;
        size_t start = 0;
        while (true) {
            const size_t comma = args[0].find(',', start);
            if (comma == std::string::npos) {
                keys.push_back(Json::string(args[0].substr(start)));
                break;
            }
            keys.push_back(Json::string(args[0].substr(start, comma - start)));
            start = comma + 1;
        }
        return report(call(client, "desktop_key",
                           Json::Object{{"keys", Json::array(std::move(keys))}}));
    }

    if (verb == "wait") {
        Json::Object params;
        if (!targetArgs(args, 0, params)) return 2;
        // wait takes "title" (not "title"+"window_id"); resolve target to one.
        if (params.contains("window_id")) {
            std::cerr << "error: wait accepts --title only\n";
            return 2;
        }
        params["timeout_ms"] = Json::integer(5000);
        if (args.size() > 2) params["timeout_ms"] = Json::integer(std::strtoll(args[2].c_str(), nullptr, 10));
        if (args.size() > 1 && args[1] == "--gone") params["gone"] = Json::boolean(true);
        return report(call(client, "desktop_wait", std::move(params)));
    }

    if (verb == "clipboard-set") {
        if (args.empty()) {
            std::cerr << "error: clipboard-set requires TEXT\n";
            return 2;
        }
        return report(call(client, "desktop_clipboard_set",
                           Json::Object{{"text", Json::string(args[0])}}));
    }

    std::cerr << "error: unknown verb '" << verb << "'\n";
    return usage();
}