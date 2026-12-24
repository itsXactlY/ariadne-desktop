// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

// DesktopCore — the §11 pipeline: pump → refresh → serialize → policy →
// verify → execute. Owns i3 connection, X clients, state, coordinator,
// verifier, policy. See core.hpp.

#include "desktop/core.hpp"

#include <sys/wait.h>
#include <unistd.h>
#include <spawn.h>
#include <fcntl.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

extern char** environ;

namespace desktop {

namespace {

std::int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

void sleepMs(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

// Resolve a targeting pair (window_id wins, then unique-substring title).
const WindowInfo* resolveTarget(const DesktopState& s, WindowId id,
                                const std::string& title, std::string& err) {
    if (id != 0) {
        const WindowInfo* w = s.find(id);
        if (w == nullptr) {
            err = "window_id " + std::to_string(static_cast<long long>(id)) +
                  " not found";
            return nullptr;
        }
        return w;
    }
    if (!title.empty()) {
        const WindowInfo* w = s.findByTitle(title);
        if (w == nullptr) {
            err = "no window matching title '" + title + "'";
            return nullptr;
        }
        return w;
    }
    err = "target required: window_id or title";
    return nullptr;
}

const char* kindName(ActionKind k) {
    switch (k) {
        case ActionKind::Launch: return "launch";
        case ActionKind::Focus: return "focus";
        case ActionKind::Click: return "click";
        case ActionKind::Scroll: return "scroll";
        case ActionKind::Type: return "type";
        case ActionKind::Key: return "key";
        case ActionKind::Close: return "close";
        case ActionKind::Wait: return "wait";
        case ActionKind::Capture: return "capture";
        case ActionKind::Observe: return "observe";
    }
    return "?";
}

// Spawn a catalog entry: fixed argv, stdio to /dev/null, explicit envp.
// No shell anywhere (§17: the catalog is the only source of argv).
// DISPLAY/XAUTHORITY are injected from the core's config, NOT inherited:
// the daemon's own environment carries no X session (the supervisor owns
// the display, session.cpp), so a raw `environ` would launch apps with no
// display at all.

DesktopResult<int> spawnApp(const AppEntry& e, const std::string& x_display,
                            const std::string& xauthority) {
    std::vector<std::string> store;
    store.reserve(e.args.size() + 1);
    store.push_back(e.executable);
    for (const auto& a : e.args) store.push_back(a);

    std::vector<char*> argv;
    argv.reserve(store.size() + 1);
    for (auto& s : store) argv.push_back(const_cast<char*>(s.c_str()));
    argv.push_back(nullptr);

    posix_spawn_file_actions_t fa;
    int rc = posix_spawn_file_actions_init(&fa);
    if (rc != 0) {
        return DesktopResult<int>::makeError(ErrorCode::Unavailable,
                                             "posix_spawn_file_actions_init");
    }
    const int devnull = ::open("/dev/null", O_RDWR);
    if (devnull >= 0) {
        posix_spawn_file_actions_adddup2(&fa, devnull, 0);
        posix_spawn_file_actions_adddup2(&fa, devnull, 1);
        posix_spawn_file_actions_adddup2(&fa, devnull, 2);
    }
    pid_t pid = 0;
    std::vector<std::string> env_store;
    for (char** it = environ; *it != nullptr; ++it) env_store.push_back(*it);
    env_store.push_back("DISPLAY=" + x_display);
    if (!xauthority.empty() && ::access(xauthority.c_str(), R_OK) == 0) {
        env_store.push_back("XAUTHORITY=" + xauthority);
    }
    // Rootless-pod reality (2026-12-19, measured): the pod runs with
    // userns=keep-id + cap-drop=ALL, so Firefox's setuid sandboxes (content,
    // RDD, GPU) cannot initialize and the browser crash-loops on every start.
    // MOZ_DISABLE_*_SANDBOX=1 is injected HERE — the one spawn path — so a
    // catalog `launch browser`, the i3 autostart and any future caller all get
    // the same envelope. The catalog stays argv-only (§17); env is core's job,
    // exactly like DISPLAY. Trade-off: the browser runs with its content
    // sandbox disabled inside this trusted desktop pod (the pod's own isolation
    // envelope is the outer wall). Documented in deployment/README.md.
    env_store.push_back("MOZ_DISABLE_CONTENT_SANDBOX=1");
    env_store.push_back("MOZ_DISABLE_RDD_SANDBOX=1");
    env_store.push_back("MOZ_DISABLE_GPU_SANDBOX=1");
    std::vector<char*> envp;
    envp.reserve(env_store.size() + 1);
    for (auto& s : env_store) envp.push_back(const_cast<char*>(s.c_str()));
    envp.push_back(nullptr);
    rc = posix_spawn(&pid, e.executable.c_str(), &fa, nullptr, argv.data(), envp.data());
    posix_spawn_file_actions_destroy(&fa);
    // The dup2 actions are consumed by posix_spawn; only now may the parent's
    // copy of the fd go. Closing it earlier made every recorded dup2 fail
    // with EBADF inside posix_spawn.
    if (devnull >= 0) ::close(devnull);
    if (rc != 0) {
        return DesktopResult<int>::makeError(ErrorCode::Unavailable,
                                             std::string("spawn ") + e.executable +
                                                 ": " + strerror(rc));
    }
    return DesktopResult<int>::makeOk(static_cast<int>(pid));
}

}  // namespace

// ── Lifecycle ───────────────────────────────────────────────────────────────

DesktopCore::DesktopCore(const DesktopConfig& config) : config_(config) {}

DesktopCore::~DesktopCore() { close(); }

DesktopResult<void> DesktopCore::open(const std::string& i3_socket) {
    if (core_open_) return DesktopResult<void>::makeOk();
    i3_socket_ = i3_socket;

    std::string err;
    auto cat = AppCatalog::loadFile(config_.paths.app_catalog, err);
    if (!cat.isOk()) {
        return DesktopResult<void>::makeError(cat.code(), cat.message());
    }
    catalog_ = std::make_unique<AppCatalog>(std::move(cat.value()));
    policy_ = std::make_unique<DesktopPolicy>(config_, *catalog_);

    auto c = i3_.connect(i3_socket, 3000);
    if (!c.isOk()) return c;

    // GET_VERSION (type 7): liveness probe + version handshake. i3 has no
    // ping; a version reply proves the socket speaks real i3 IPC.
    auto ver = i3_.version(2000);
    if (!ver.isOk()) { i3_.disconnect(); return ver.errorAs<void>(); }

    // Sync-only mode: i3-ipc.hpp forbids mixing command() and the event
    // stream on one socket (events interleave with replies). The core never
    // subscribes; freshness comes from get_tree before every dispatch and
    // verification. Event-driven updates arrive when a dedicated second
    // connection is added.
    CaptureSettings cs;
    cs.max_bytes = config_.capture.max_png_bytes;
    cs.prefer_shm = config_.capture.prefer_shm;
    auto cap = capture_.open(config_.display.x_display,
                             config_.display.xauthority_path, cs);
    if (!cap.isOk()) {
        i3_.disconnect();
        return cap;
    }
    auto inp = input_.open(config_.display.x_display,
                           config_.display.xauthority_path);
    if (!inp.isOk()) {
        capture_.close();
        i3_.disconnect();
        return inp;
    }
    auto clip = clipboard_.open(config_.display.x_display,
                                config_.display.xauthority_path);
    if (!clip.isOk()) {
        input_.close();
        capture_.close();
        i3_.disconnect();
        return clip;
    }

    auto rs = refreshState();
    if (!rs.isOk()) {
        clipboard_.close();
        input_.close();
        capture_.close();
        i3_.disconnect();
        return rs;
    }
    core_open_ = true;
    return DesktopResult<void>::makeOk();
}

void DesktopCore::close() {
    if (!core_open_ && !i3_.connected()) {
        clipboard_.close();
        input_.close();
        capture_.close();
        return;
    }
    clipboard_.close();
    input_.close();
    capture_.close();
    i3_.disconnect();
    coordinator_.reset();
    core_open_ = false;
}

// ── Event pump / state refresh ─────────────────────────────────────────────

void DesktopCore::pumpEvents() {
    if (!core_open_) return;
    // Sync-only i3 mode: no events are subscribed, so the pump is purely a
    // liveness probe — a dead socket (EOF/EPIPE) is detected here and the
    // connection dropped; the next refreshState() reconnects.
    std::vector<I3Event> events;
    if (!i3_.pump(events, 0)) {
        i3_.disconnect();
    }
    clipboard_.pump();  // keeps CLIPBOARD_OWNER bookkeeping current
}

DesktopResult<void> DesktopCore::refreshState() {
    // Reconnect (bounded) when the connection died since the last pump.
    for (int attempt = 0; attempt < 3 && !i3_.connected(); ++attempt) {
        auto c = i3_.connect(i3_socket_, 1000);
        if (c.isOk()) break;
        if (attempt == 2) {
            return DesktopResult<void>::makeError(
                ErrorCode::NotReady,
                "i3 not connected and reconnect failed: " + c.message());
        }
        sleepMs(100);
    }
    auto tree = i3_.getTree(3000);
    if (!tree.isOk()) {
        return DesktopResult<void>::makeError(tree.code(), tree.message());
    }
    std::vector<std::string> names;
    auto ws = i3_.getWorkspaces(3000);
    if (ws.isOk() && ws.value().isArray()) {
        for (const Json& w : ws.value().asArray()) {
            if (w.isObject() && w.contains("name") && w["name"].isString()) {
                names.push_back(w["name"].asString());
            }
        }
    }
    std::string err;
    auto r = state_.applyTree(tree.value(), names, err);
    if (!r.isOk()) {
        return DesktopResult<void>::makeError(
            r.code(), err.empty() ? r.message() : err);
    }
    return DesktopResult<void>::makeOk();
}

DesktopResult<CapturedFrame> DesktopCore::captureNow() {
    if (!core_open_) {
        return DesktopResult<CapturedFrame>::makeError(ErrorCode::NotReady,
                                                       "core not open");
    }
    // The core owns the CaptureId counter; capture() stamps the id we pass.
    const CaptureId id = ++last_capture_id_;
    auto frame = capture_.capture(id);
    if (!frame.isOk()) return frame;
    if (config_.capture.max_png_bytes > 0 &&
        frame.value().png.size() >
            static_cast<std::size_t>(config_.capture.max_png_bytes)) {
        // §9: size the response can't carry — fail with the configured limit.
        return DesktopResult<CapturedFrame>::makeError(
            ErrorCode::ProtocolError,
            "PNG exceeds configured max_png_bytes");
    }
    return frame;
}

// ── Read-only surface ───────────────────────────────────────────────────────

DesktopResult<Json> DesktopCore::status() {
    Json::Object o;
    o["revision"] = Json::integer(static_cast<long long>(state_.revision()));
    o["window_count"] = Json::integer(static_cast<long long>(state_.windows().size()));
    o["i3_connected"] = Json::boolean(i3_.connected());
    o["capture_backend"] = Json::string(capture_.backend());
    if (const WindowInfo* f = state_.focused()) {
        o["focused_window"] = Json::string(f->title);
    } else {
        o["focused_window"] = Json::string("");
    }
    o["focused_workspace"] = Json::string(state_.focusedWorkspace());
    o["catalog"] = Json::string(catalog_ != nullptr ? catalog_->describe() : "");
    o["config"] = Json::string(config_.describe());
    return DesktopResult<Json>::makeOk(Json::object(std::move(o)));
}

DesktopResult<Json> DesktopCore::snapshot(std::vector<std::uint8_t>* png_out) {
    if (!core_open_) {
        return DesktopResult<Json>::makeError(ErrorCode::NotReady, "core not open");
    }
    auto r = refreshState();
    if (!r.isOk()) return r.errorAs<Json>();
    auto frame = captureNow();
    if (!frame.isOk()) return frame.errorAs<Json>();
    if (png_out != nullptr) *png_out = std::move(frame.value().png);

    const DesktopSnapshot snap = state_.snapshot(frame.value().id, nowMs());

    Json::Object o;
    o["revision"] = Json::integer(static_cast<long long>(snap.revision));
    o["capture_id"] = Json::integer(static_cast<long long>(snap.capture_id));
    o["timestamp_ms"] = Json::integer(static_cast<long long>(snap.timestamp_ms));
    Json::Array windows;
    for (const WindowInfo& w : snap.windows) {
        Json::Object wo;
        wo["id"] = Json::integer(w.id);
        wo["title"] = Json::string(w.title);
        wo["workspace"] = Json::string(w.workspace);
        wo["x"] = Json::integer(w.geometry.x);
        wo["y"] = Json::integer(w.geometry.y);
        wo["width"] = Json::integer(w.geometry.width);
        wo["height"] = Json::integer(w.geometry.height);
        wo["focused"] = Json::boolean(w.focused);
        wo["floating"] = Json::boolean(w.floating);
        wo["visible"] = Json::boolean(w.visible);
        windows.push_back(Json::object(std::move(wo)));
    }
    o["windows"] = Json::array(std::move(windows));
    o["focused_window_title"] = Json::string(snap.focused_window_title);
    o["focused_workspace"] = Json::string(snap.focused_workspace);
    return DesktopResult<Json>::makeOk(Json::object(std::move(o)));
}

// ── Typed action entry points ───────────────────────────────────────────────

DesktopResult<Json> DesktopCore::launch(const std::string& app_id) {
    DesktopAction a;
    a.kind = ActionKind::Launch;
    a.app_id = app_id;
    a.id = next_action_id_++;
    return dispatch(a);
}

DesktopResult<Json> DesktopCore::focus(WindowId id) {
    DesktopAction a;
    a.kind = ActionKind::Focus;
    a.window_id = id;
    a.id = next_action_id_++;
    return dispatch(a);
}

DesktopResult<Json> DesktopCore::focusTitle(const std::string& title) {
    DesktopAction a;
    a.kind = ActionKind::Focus;
    a.title_hint = title;
    a.id = next_action_id_++;
    return dispatch(a);
}

DesktopResult<Json> DesktopCore::click(WindowId id, const std::string& title_hint,
                                       int dx, int dy, bool right,
                                       bool double_click,
                                       const Grounding& grounding) {
    DesktopAction a;
    a.kind = ActionKind::Click;
    a.window_id = id;
    a.title_hint = title_hint;
    a.offset = {dx, dy};
    a.button_right = right;
    a.double_click = double_click;
    a.capture_id = grounding.capture_id;
    a.grounding_revision = grounding.revision;
    a.id = next_action_id_++;
    return dispatch(a);
}

DesktopResult<Json> DesktopCore::type(const std::string& utf8, bool secret) {
    DesktopAction a;
    a.kind = ActionKind::Type;
    a.text = utf8;
    a.secret = secret;
    a.id = next_action_id_++;
    return dispatch(a);
}

DesktopResult<Json> DesktopCore::key(const std::vector<std::string>& keys) {
    DesktopAction a;
    a.kind = ActionKind::Key;
    a.keys = keys;
    a.id = next_action_id_++;
    return dispatch(a);
}

DesktopResult<Json> DesktopCore::scroll(WindowId id, const std::string& title_hint,
                                        int clicks, const Grounding& grounding) {
    DesktopAction a;
    a.kind = ActionKind::Scroll;
    a.window_id = id;
    a.title_hint = title_hint;
    a.scroll_clicks = clicks;
    a.capture_id = grounding.capture_id;
    a.grounding_revision = grounding.revision;
    a.id = next_action_id_++;
    return dispatch(a);
}

DesktopResult<Json> DesktopCore::closeWindow(WindowId id,
                                             const std::string& title_hint) {
    DesktopAction a;
    a.kind = ActionKind::Close;
    a.window_id = id;
    a.title_hint = title_hint;
    a.id = next_action_id_++;
    return dispatch(a);
}

DesktopResult<Json> DesktopCore::wait(const std::string& title, bool gone,
                                      int timeout_ms) {
    if (!core_open_) {
        return DesktopResult<Json>::makeError(ErrorCode::NotReady,
                                              "core not open");
    }
    if (title.empty()) {
        return DesktopResult<Json>::makeError(ErrorCode::InvalidRequest,
                                              "wait requires a title");
    }
    if (timeout_ms <= 0) timeout_ms = 5000;
    if (timeout_ms > 30000) timeout_ms = 30000;

    bool refresh_failed = false;
    const bool met = ActionVerifier::waitForCondition(
        title, gone, timeout_ms,
        [&]() {
            const auto r = refreshState();
            if (!r.isOk()) refresh_failed = true;
            return r.isOk();
        },
        [&](const std::string& t) { return state_.findByTitle(t); });

    Json::Object o;
    o["title"] = Json::string(title);
    o["gone"] = Json::boolean(gone);
    o["condition_met"] = Json::boolean(met);
    if (met) return DesktopResult<Json>::makeOk(Json::object(std::move(o)));
    if (refresh_failed) {
        return DesktopResult<Json>::makeError(
            ErrorCode::NotReady, "wait: state refresh failed during polling");
    }
    return DesktopResult<Json>::makeError(
        ErrorCode::Timeout,
        "wait: condition not met within " + std::to_string(timeout_ms) + " ms");
}

DesktopResult<Json> DesktopCore::clipboardSet(const std::string& text) {
    if (!core_open_) {
        return DesktopResult<Json>::makeError(ErrorCode::NotReady,
                                              "core not open");
    }
    auto r = clipboard_.setText(text);
    if (!r.isOk()) return r.errorAs<Json>();
    Json::Object o;
    o["set"] = Json::boolean(true);
    o["bytes"] = Json::integer(static_cast<long long>(text.size()));
    return DesktopResult<Json>::makeOk(Json::object(std::move(o)));
}

// ── The pipeline ────────────────────────────────────────────────────────────

DesktopResult<Json> DesktopCore::dispatch(const DesktopAction& action) {
    if (!core_open_) {
        return DesktopResult<Json>::makeError(ErrorCode::NotReady,
                                              "core not open");
    }
    pumpEvents();
    auto rs = refreshState();
    if (!rs.isOk()) return rs.errorAs<Json>();

    // One mutating action at a time (§9.2).
    if (!coordinator_.tryBegin(action.id)) {
        return DesktopResult<Json>::makeError(
            ErrorCode::Busy, "another action is in flight");
    }
    struct Guard {
        ActionCoordinator* c;
        ActionId id;
        ~Guard() { c->end(id); }
    } guard{&coordinator_, action.id};

    DesktopAction a = action;

    // Target resolution against the freshly refreshed tree.
    if (a.kind == ActionKind::Focus || a.kind == ActionKind::Close ||
        a.kind == ActionKind::Click || a.kind == ActionKind::Scroll) {
        std::string rerr;
        const WindowInfo* w = resolveTarget(state_, a.window_id, a.title_hint, rerr);
        if (w == nullptr) {
            ActionResult res;
            res.id = action.id;
            res.state = ActionState::Rejected;
            res.detail = rerr;
            res.error = ErrorCode::NotFound;
            res.revision_after = state_.revision();
            logAction(action, res);
            return DesktopResult<Json>::makeError(ErrorCode::NotFound, rerr);
        }
        a.window_id = w->id;
        if (a.title_hint.empty()) a.title_hint = w->title;
    }

    // Strict grounding gate for coordinate actions (§10): stale capture_id or
    // revision is the dedicated protocol-level StaleSession error, checked
    // before policy so it wins over a generic Rejected verdict. Policy rule 3
    // remains as defense-in-depth for direct evaluate() callers.
    {
        std::string gerr;
        auto g = verifier_.checkGrounding(a, state_, last_capture_id_, gerr);
        if (!g.isOk()) return g.errorAs<Json>();
    }

    // Policy gate (§10).
    bool grounding_current = true;
    if (a.kind == ActionKind::Click || a.kind == ActionKind::Scroll) {
        grounding_current = (a.capture_id != 0 &&
                             a.capture_id == last_capture_id_ &&
                             a.grounding_revision == state_.revision());
    }
    const DesktopPolicy::Decision decision = policy_->evaluate(a, grounding_current);
    if (decision.verdict == DesktopPolicy::Verdict::Deny) {
        ActionResult res;
        res.id = a.id;
        res.state = ActionState::Rejected;
        res.detail = decision.reason;
        res.error = ErrorCode::Rejected;
        res.revision_after = state_.revision();
        logAction(a, res);
        return DesktopResult<Json>::makeError(ErrorCode::Rejected, decision.reason);
    }
    if (decision.verdict == DesktopPolicy::Verdict::NeedApproval) {
        // MVP has no approval channel yet: fail closed rather than act.
        const std::string why = decision.reason +
                                " (no approval channel in this build)";
        ActionResult res;
        res.id = a.id;
        res.state = ActionState::Rejected;
        res.detail = why;
        res.error = ErrorCode::Rejected;
        res.revision_after = state_.revision();
        logAction(a, res);
        return DesktopResult<Json>::makeError(ErrorCode::Rejected, why);
    }

    const DesktopState before = state_;

    auto exec = executeAction(a);
    if (!exec.isOk()) {
        ActionResult res;
        res.id = a.id;
        res.state = ActionState::Failed;
        res.detail = exec.message();
        res.error = exec.code();
        res.revision_after = state_.revision();
        logAction(a, res);
        return DesktopResult<Json>::makeError(exec.code(), exec.message());
    }

    // Launch settles: bounded wait until a window not present in `before`
    // appears (xterm can take >250ms to map; §10: verified-or-unknown).
    if (a.kind == ActionKind::Launch) {
        const std::int64_t deadline = nowMs() + 2500;
        for (;;) {
            bool appeared = false;
            for (const WindowInfo& w : state_.windows()) {
                bool known = false;
                for (const WindowInfo& bw : before.windows()) {
                    if (bw.id == w.id) { known = true; break; }
                }
                if (!known) { appeared = true; break; }
            }
            if (appeared || nowMs() >= deadline) break;
            pumpEvents();
            if (!refreshState().isOk()) break;
            sleepMs(50);
        }
    }

    // Focus/Close settle: i3 replies to `focus`/`kill` before the transition
    // lands in the tree, so a single immediate refresh is a race (observed
    // flake: close verified or FAILED run-to-run). Bounded wait until the
    // postcondition holds; on deadline the verifier judges the final tree.
    if (a.kind == ActionKind::Focus || a.kind == ActionKind::Close) {
        const std::int64_t deadline = nowMs() + 2500;
        for (;;) {
            bool settled = false;
            const WindowInfo* w = state_.find(a.window_id);
            if (a.kind == ActionKind::Focus) {
                settled = (w != nullptr && w->focused);
            } else {
                settled = (w == nullptr);
            }
            if (settled || nowMs() >= deadline) break;
            pumpEvents();
            if (!refreshState().isOk()) break;
            sleepMs(50);
        }
    }

    const ActionResult res = verifyAction(a, before);
    logAction(a, res);

    Json::Object o;
    o["action_id"] = Json::integer(static_cast<long long>(a.id));
    o["state"] = Json::string(actionStateToString(res.state));
    o["ok"] = Json::boolean(res.ok);
    o["detail"] = Json::string(res.detail);
    o["revision"] = Json::integer(static_cast<long long>(res.revision_after));
    if (res.capture_after != 0) {
        o["capture_id"] = Json::integer(static_cast<long long>(res.capture_after));
    }
    if (res.ok) return DesktopResult<Json>::makeOk(Json::object(std::move(o)));
    return DesktopResult<Json>::makeError(
        res.error,
        std::string("state=") + actionStateToString(res.state) + ": " + res.detail);
}

// i3 criteria selecting a window by X window ID (hex form, as xwininfo
// prints it). Verified against i3 4.25.1: [id="0x..."] focus / kill succeed;
// bare "focus" without criteria fails. The id token in the criteria parser
// (src/commands_parser.c token list: 'class','instance',...,'id',...) matches
// the _NET_WM window, i.e. the tree's "window" field = our WindowId.
static std::string windowCriteria(WindowId id) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "[id=\"0x%x\"]", static_cast<unsigned>(id));
    return std::string(buf);
}

DesktopResult<void> DesktopCore::executeAction(const DesktopAction& a) {
    switch (a.kind) {
        case ActionKind::Launch: {
            const AppEntry* e = catalog_->find(a.app_id);
            if (e == nullptr || !e->enabled) {
                return DesktopResult<void>::makeError(
                    ErrorCode::NotFound, "app not launchable: " + a.app_id);
            }
            auto sp = spawnApp(*e, config_.display.x_display,
                               config_.display.xauthority_path);
            if (!sp.isOk()) {
                return DesktopResult<void>::makeError(sp.code(), sp.message());
            }
            return DesktopResult<void>::makeOk();
        }
        case ActionKind::Focus: {
            auto r = i3_.command(windowCriteria(a.window_id) + " focus", 3000);
            if (!r.isOk()) {
                return DesktopResult<void>::makeError(r.code(), r.message());
            }
            return DesktopResult<void>::makeOk();
        }
        case ActionKind::Close: {
            auto r = i3_.command(windowCriteria(a.window_id) + " kill", 3000);
            if (!r.isOk()) {
                return DesktopResult<void>::makeError(r.code(), r.message());
            }
            return DesktopResult<void>::makeOk();
        }
        case ActionKind::Click: {
            const WindowInfo* w = state_.find(a.window_id);
            if (w == nullptr) {
                return DesktopResult<void>::makeError(
                    ErrorCode::NotFound, "window vanished before dispatch");
            }
            const Point p = X11Input::resolveTarget(*w, a.offset.x, a.offset.y);
            return input_.click(p.x, p.y, a.button_right, a.double_click);
        }
        case ActionKind::Scroll: {
            const WindowInfo* w = state_.find(a.window_id);
            if (w == nullptr) {
                return DesktopResult<void>::makeError(
                    ErrorCode::NotFound, "window vanished before dispatch");
            }
            const Point p = X11Input::resolveTarget(*w, a.offset.x, a.offset.y);
            return input_.scroll(p.x, p.y, a.scroll_clicks);
        }
        case ActionKind::Type:
            return input_.typeText(clipboard_, a.text);
        case ActionKind::Key:
            return input_.keyCombo(a.keys);
        default:
            return DesktopResult<void>::makeError(
                ErrorCode::InvalidRequest,
                std::string("kind not executable: ") + kindName(a.kind));
    }
}

ActionResult DesktopCore::verifyAction(const DesktopAction& action,
                                       const DesktopState& before) {
    ActionResult r;
    r.id = action.id;
    pumpEvents();
    const auto rr = refreshState();
    if (!rr.isOk()) {
        r.state = ActionState::Unknown;
        r.detail = "post-action state refresh failed: " + rr.message();
        r.error = ErrorCode::Unavailable;
        return r;
    }
    bool capture_valid = false;
    if (action.kind == ActionKind::Launch) {
        // Evidence for "did the window actually appear": a fresh capture.
        auto f = captureNow();
        capture_valid = f.isOk();
        if (f.isOk()) r.capture_after = f.value().id;
    }
    const ActionVerifier::Evidence ev =
        verifier_.verify(action, before, state_, capture_valid);
    r.state = ev.state;
    r.detail = ev.detail;
    // Dispatched counts as ok: the event was injected and nothing
    // contradicts it. §10 verified-or-unknown governs postcondition claims,
    // not dispatch success; the response still carries state=DISPATCHED so
    // callers can tell injection from verification.
    r.ok = (ev.state == ActionState::Verified ||
            ev.state == ActionState::Executed ||
            ev.state == ActionState::Dispatched);
    r.revision_after = state_.revision();
    if (!r.ok && r.error == ErrorCode::Unavailable) {
        r.error = ErrorCode::VerificationFailed;
    }
    return r;
}

void DesktopCore::logAction(const DesktopAction& action,
                            const ActionResult& result) {
    std::string target = action.title_hint.empty()
                             ? std::to_string(static_cast<long long>(action.window_id))
                             : action.title_hint;
    const char* extra = (action.kind == ActionKind::Type) ? " text=<redacted>" : "";
    std::fprintf(stderr,
                 "desktopd: action id=%lld kind=%s target='%s' state=%s "
                 "detail='%s'%s\n",
                 static_cast<long long>(action.id), kindName(action.kind),
                 target.c_str(), actionStateToString(result.state),
                 result.detail.c_str(), extra);
}

}  // namespace desktop