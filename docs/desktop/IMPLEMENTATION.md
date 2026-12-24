<!-- Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial -->

# IMPLEMENTATION — ariadne-desktop code structure and build

Companion to PLAN.md (the contract). PLAN.md §4/§5/§15 are the normative
spec; this document describes what the code actually does. Where the two
diverge, the code here is the current truth and the divergence is noted.

## 1. File organization

The subsystem is a standalone C++20 tree with no dependency on the ariadne
or limbo-engine repos. One binary ships: `desktopd` (the container's PID 1).

### src/desktopd/ — daemon entry point

| File | Responsibility |
|---|---|
| `desktopd_main.cpp` | Container PID 1. Signal handling (SIGTERM/SIGINT → clean stop, SIGPIPE ignored), strict config load (`DESKTOPD_CONFIG`, missing file → safe defaults), supervisor startup, bounded wait for session READY, `DesktopCore::open()` on the pinned i3 socket, server bind + tool-handler install, serve loop (`supervisor.poll()` / `core.pumpEvents()` / `server.tick(50)`). Configuration arrives via env: `DESKTOPD_SOCKET`, `DESKTOPD_RUNTIME_DIR`, `DESKTOPD_DISPLAY`, `DESKTOPD_I3_CONFIG`, `DESKTOPD_SCREEN`, `DESKTOPD_NO_VNC`, `DESKTOPD_CONFIG`. If the session never reaches READY the daemon still serves, with tools disabled and health reported FAILED — a bounded failure is still serviceable. |

### src/desktop/ — the subsystem (18 translation units)

| File | Responsibility |
|---|---|
| `session.cpp` | `SessionSupervisor` — the child-stack supervisor (PLAN.md §4.3). posix_spawn of Xvfb, dbus-daemon, i3, x11vnc with explicit argv/envp only; startup sequencing; readiness probes; crash detection and bounded restart. See §3 below. |
| `core.cpp` | `DesktopCore` — the §11 pipeline: pump → refresh → serialize → policy → verify → execute. Owns the i3 connection, X clients (capture/input/clipboard), `DesktopState`, coordinator, verifier, policy. Single dispatch point for every mutating action; assigns CaptureId/ActionId/Revision monotonically; logs every action with secrets redacted. |
| `server.cpp` | `DesktopServer` — Unix-domain control socket. Single-threaded poll() loop, no mutex anywhere; one outstanding action, one client connection at a time (one-shot per connection); concurrent connects refused with Busy at the transport layer. |
| `client.cpp` | `DesktopClient` — the C++ UDS client. Not thread-safe; each `call()` owns its connection (connect → one frame → one response → close), bounded by a call deadline. Error mapping pinned by tests: transport loss → Disconnected, deadline → Timeout, bad frame/envelope → ProtocolError. |
| `protocol.cpp` | Wire framing + envelope codec (PLAN.md §9.1): `uint32 metadata_length | uint32 binary_length | metadata JSON | binary payload`, all lengths uint32 LE, limits 1 MiB control / 8 MiB binary, every length validated before any allocation. `FrameReader` never assumes one read() delivers one frame. |
| `i3_ipc.cpp` | `I3IpcClient` — native i3 IPC (PLAN.md §5). Framing: literal 6-byte `"i3-ipc"` magic, uint32 LE payload length, uint32 LE message type, payload. Stream parser handles partial reads and coalesced events; reconnect without duplicating subscriptions. No `i3-msg` subprocess anywhere. |
| `state.cpp` | `DesktopState` — in-memory window/workspace state with monotonic revisions (§5.1). Truth is i3 `GET_TREE` replies; events only trigger re-fetches. i3 tree rects are parent-relative and are accumulated into absolute geometry here. Revision bumps iff observable state changed — identical input yields identical revision (idempotent). |
| `capture.cpp` | `X11Capture` — full-desktop screenshot (§6). MIT-SHM (`XShmGetImage`) when the extension is present, plain `XGetImage` otherwise; backend chosen at open() and reported, never silently switched mid-session. Output is always a complete PNG ≤ the size bound — oversize is an error, not a truncation. Native SHA-256 (FIPS 180-4, no crypto dependency) for capture ids; libpng for encoding. Pixel convention: ARGB rows, top-down, 4 bytes/px. |
| `input.cpp` | `X11Input` — synthetic input via XTEST (§7). XTEST is required (open() returns NotReady without it). Coordinates are ROOT-relative; `resolveTarget()` (pure) maps window-relative targeting and clamps into the window geometry. Guaranteed release: no early return between a press and its release, chords resolved up front. `typeText()` pastes via the clipboard — see §4. |
| `clipboard.cpp` | `ClipboardService` — minimal X11 selection owner for UTF-8 text (§7.2). One dedicated unmapped window owns CLIPBOARD + PRIMARY while text is set; answers SelectionRequests for UTF8_STRING/TEXT; `getText()` pumps its own event queue under a bounded timeout. |
| `verifier.cpp` | `ActionVerifier` — evidence-based postconditions (§10). See §4 below. |
| `policy.cpp` | `DesktopPolicy` — pre-dispatch gate (§17.5–17.10), first failing check wins: catalog allowlist for Launch → secret-type approval → coordinate-action grounding → protected-window-title refusal for Close. Reason text is redacted by omission: it never contains the typed text. |
| `coordinator.cpp` | `ActionCoordinator` — single in-flight slot (§9.2). No mutex: the daemon is one event loop; `waitForRelease` is a bounded spin while the caller keeps pumping. Read-only actions bypass it. |
| `app_catalog.cpp` | `AppCatalog` — the launch allowlist (§8). Strict parser for a fixed-schema YAML subset (`deployment/applications/applications.yaml`); any violation rejects the whole file (unknown keys, relative executables, duplicate ids, tabs in indentation). The model provides an app id, never a path. |
| `config.cpp` | `DesktopConfig` — strict JSON config load. Unknown keys at ANY level are rejected; missing/unreadable file yields safe defaults (approvals on, no autostart), not an error. |
| `tool_schema.cpp` | `NativeToolSet` — the 11 tool definitions and strict param validation (§9.1, §11): `desktop_status`, `desktop_snapshot`, `desktop_launch`, `desktop_focus`, `desktop_click`, `desktop_type`, `desktop_key`, `desktop_scroll`, `desktop_wait`, `desktop_close`, `desktop_clipboard_set`. Unknown keys rejected; this is the single source of truth for server-side validation. |
| `tool_handler.cpp` | `ToolHandler` — wire request → DesktopCore dispatch. Enforces core-open, strict validation, and the window_id XOR title targeting rule (the schema cannot express it in the minimal validator); snapshot PNG bytes ride along as the frame's binary payload. |
| `json.cpp` | Minimal JSON value type for the envelope — value semantics, strict bounded parse, compact serialize, insertion-sorted object keys. No third-party dependency. |

### include/desktop/ — headers (22)

One header per unit, each opening with its ownership contract and PLAN.md
section reference. Notable beyond the pairs above:

- `types.hpp` — domain value types (`WindowId`, `Rect`, `WindowInfo`, …) and `HealthState`.
- `errors.hpp` — `DesktopResult<T>` + `ErrorCode` categories (the §4.1 list: `runtime_unavailable`, `stale_revision`, `action_rejected`, …). Wire code strings are the snake_case enum names.
- `action.hpp` — `DesktopAction`/`ActionResult` vocabulary with explicit `ActionState`; the header states the rule outright: "XTEST bytes went out" is NEVER reported as Verified.
- `session.hpp` — `SessionSupervisor` + `SupervisorConfig` (defaults: display 0, runtime dir `/run/ariadne`, screen `1600x1000x24`, VNC port 5900, startup timeout 30 s, `max_restarts = 2`).
- `accessibility.hpp`, `x_alive.hpp` — the §12 structured-observation layer (focused window, tree listing, clipboard — no AT-SPI stack in the pod) and the liveness guard shared by the X clients.

Note vs PLAN.md §4: the contract's `supervisor.cpp`/`process.cpp`/`window.cpp`
are folded into `session.cpp` and `state.cpp`; `desktopd_main.cpp` lives in
`src/desktopd/`, not `src/desktop/`. There is no `src/tools/` yet — tool
schemas and the dispatch handler live in `src/desktop/` (`tool_schema.cpp`,
`tool_handler.cpp`); the host-side tool-factory integration is a deferred
wave.

### tests/ — 12 standalone CHECK binaries + fixtures

`*_test.cpp` (each auto-registered by the wildcard build, see §2):
`app_catalog`, `capture`, `client`, `clipboard`, `config`,
`desktop_protocol`, `desktop_session`, `i3_ipc`, `input`, `integration`,
`policy`, `state`. `test_common.hpp` provides CHECK/CHECK_EQ (record, don't
abort) and per-test scratch dirs under `$DD_TEST_TMP`. `test_i3_fake.hpp` is
the fake i3 server; `fixture_xapp.cpp` is the standalone counter X11 app
driven by `dd_integration_tests` (located next to the test executable or via
`$DD_FIXTURE`); `fixture_selftest.sh` checks the fixture itself.

### deployment/ — image, pod, scripts

`Containerfile` (multi-stage, see §2), `config/i3.config`,
`applications/applications.yaml`, `quadlet/` (pod + container),
`scripts/build-image.sh` / `create-pod.sh` / `start-pod.sh` / `stop-pod.sh` /
`inspect-pod.sh` / `smoke-test.sh`, and `.build-manifest` (written by
build-image.sh; PLAN.md §15 provenance).

## 2. Build system

### Root Makefile + mk/desktop.mk

The root `Makefile` is a thin shell: `BUILD ?= build`, includes
`mk/desktop.mk`, and defines `all` (= desktopd + every test), `test`,
`clean`. All substance lives in the fragment, per PLAN.md §15:

```
make BUILD=build          # default; builds $(BUILD)/desktopd + all test bins
make test                 # runs every $(BUILD)/dd_*_tests with DD_TEST_TMP=$(BUILD)/tmp
```

The `BUILD=` dir is the whole build-output convention: every artifact lands
under it (`$(BUILD)/desktopd`, `$(BUILD)/dd_<name>_tests`,
`$(BUILD)/fixture_xapp`), `mkdir -p`'d on demand, and `make clean` is a
single `rm -rf $(BUILD)`. The repo's `build_w1_*` dirs are exactly this
pattern.

`mk/desktop.mk` details:

- **No per-TU objects.** Every binary is a single-invocation whole-target
  link: `g++ -std=c++20 -Wall -Wextra -Werror -O2 -pipe -Iinclude` over all
  18 `DESKTOP_SRC` files at once. `-Werror` is never weakened (§15).
- **Link libs:** `-lX11 -lXext -lXtst -lpng` — X11/XTEST client libs,
  MIT-SHM (Xext), and libpng for capture encoding. Nothing else; no
  third-party JSON/crypto/PNG libraries.
- **Test registration by wildcard.** `TEST_SRC := $(wildcard tests/*_test.cpp)`;
  each becomes `$(BUILD)/dd_<name>_tests`, linked with the same subsystem
  sources minus `desktopd_main.cpp`. Adding a test file is the only step
  needed — no other registration (§15/§16).
- **`manifest-info`** prints `compiler=` and `build_flags=`; the Containerfile's
  builder stage runs it (plus `sha256sum build/desktopd`) into
  `/src/build-info.txt`, which `scripts/build-image.sh` extracts together with
  the git commit, image digest, base image, and runtime package versions into
  `deployment/.build-manifest`. That is the §15 provenance chain.

### Container build (deployment/Containerfile)

Two stages off one digest-pinned `debian:stable-slim` base
(`DEBIAN_BASE` ARG; digest re-verified against `.build-manifest` on every
build):

1. **builder** — g++/make + `libx11-dev libxext-dev libxtst-dev libpng-dev`;
   copies only `Makefile mk/ include/ src/` (`.containerignore` keeps the
   rest out of the context); runs `make BUILD=build build/desktopd` and
   records provenance.
2. **runtime** — no toolchain. Installs `xvfb i3 x11vnc xterm xauth dbus-x11`
   plus the three X11 runtime libs and libpng, fonts, procps; creates user
   `ariadne` (uid/gid 1000); copies in the single `desktopd` binary plus the
   i3 config and applications manifest at fixed paths; sets `XDG_RUNTIME_DIR`
   and the `DESKTOPD_*` env defaults; `USER ariadne`;
   `ENTRYPOINT ["/usr/local/bin/desktopd"]`.

The image never depends on the host's compiler or dev libraries; the final
stage carries one new binary and nothing build-related.

## 3. Runtime process model

`desktopd` is the container's PID 1 and the only long-lived process. It is
single-threaded: the serve loop pumps the supervisor, the core's event queue,
and the socket server in one tick (50 ms).

### The supervisor (src/desktop/session.cpp)

`SessionSupervisor` owns exactly the child stack — Xvfb, session dbus-daemon,
i3, x11vnc — and nothing else. Every child is spawned via `posix_spawn` with
explicit argv and envp; no `/bin/sh -c`, no model-generated command strings,
no PATH search (argv[0] is resolved to an absolute path before spawn, because
glibc's posix_spawn does not search PATH). Children get signals masked to
empty with default dispositions — the PID 1 case: signals meant for the
daemon must not leak into children.

**Startup sequence** (`start()` → `startSequence()`), matching PLAN.md §4.3:

1. mkdir the runtime dir 0700.
2. Generate the Xauthority cookie — 16 random bytes from `/dev/urandom`,
   hex-encoded, written with `xauth add` (NOT §4.3's `xauth generate`:
   generate needs a running X server, which does not exist yet at this step).
3. Start Xvfb (`:0`, configured screen, `-nolisten tcp`, cookie auth).
4. Verify X readiness = the X11 lock socket `/tmp/.X11-unix/X<n>` exists
   *while our own Xvfb is still alive* (a socket alone can belong to a
   foreign server); bounded 10 s; Xvfb death during startup is hard failure.
5. Start `dbus-daemon --session --print-address=1`, capturing the printed
   address over a pipe (bounded 5 s); verify the bus socket exists.
6. Start i3 with `I3SOCK` pinned to `<runtime_dir>/i3.sock`. Two quirks are
   load-bearing and documented in the code: i3 reads the env var **`I3SOCK`**
   (`I3SOCKET` is silently ignored), and the socket path is unlinked first so
   a stale socket from a previous generation cannot fool the probe.
7. Readiness = the pinned I3SOCK exists, bounded 10 s, with i3-death
   detection during the wait.
8. x11vnc — *optional by design*: skipped when disabled
   (`DESKTOPD_NO_VNC`), when the binary is missing, or when
   `<runtime_dir>/vnc.passwd` has not been provisioned (§17.10 requires an
   authenticated VNC endpoint; unauthenticated = refuse, desktop runs
   headless). When started: `-localhost -viewonly -forever -shared -rfbauth`.
   Readiness = TCP probe of 127.0.0.1:5900, bounded 5 s; a missing VNC server
   never blocks the desktop — log and continue.
9. Health → READY. Any step failure routes through `failAt()`, which names
   the failing step with errno context — the generic "sequence failed" is
   never reported without it.

**Crash handling** (`poll()` → `reapDead()` → `handleCrash()`), one crash per
tick:

- **Reaping is per-pid, never `waitpid(-1)`.** A `waitpid(-1)` sweep would
  steal deaths from any other supervisor in the process (the integration test
  runs two), and a stolen reap is lost: the pid is gone before the owner can
  attribute it. Every live child is tracked in `children_`; deaths are queued
  and drained one per tick, with stale entries (pids no longer tracked — a
  restart replaced the stack underneath) skipped.
- **VNC death is tolerated** — the viewer is a convenience, not the desktop.
- **i3 death → i3-only restart** against the existing runtime (same cookie,
  same D-Bus address, same pinned I3SOCK): respawning the whole stack would
  collide with the live Xvfb on the same display number.
- **Xvfb or D-Bus death → full controlled restart**: terminate dependents in
  reverse launch order, then re-run the sequence.
- **Bounded, never unbounded**: `max_restarts` (default 2) with linear
  backoff (1 s × restart count). Exhaustion → health FAILED, stack torn down,
  socket keeps serving `health=FAILED` until signalled.
- **Shutdown** (`stop()`) terminates in reverse launch order — VNC, i3, D-Bus,
  Xvfb — SIGTERM, 2 s, then SIGKILL.

This is also GUARDRAILS G1's enforcement point: the `::kill(pid, …)` calls
here are the only sanctioned kills in the repo, every pid is one this process
spawned, and they all execute inside the container's PID namespace — the host
display stack is structurally unreachable.

## 4. Key implementation decisions

**i3 wire protocol, not i3-msg.** All WM interaction is the native
`I3IpcClient` (§5): literal `"i3-ipc"` magic + LE length + LE type framing,
stream-safe parsing (partial reads, coalesced events), reconnect that does
not duplicate subscriptions. `i3-msg` is never spawned per operation. State
truth is `GET_TREE`, folded into `DesktopState` with monotonic, idempotent
revisions; event delivery only triggers re-fetches.

**XTEST for all input.** Every synthetic motion/click/key goes through
`XTestFake*Event` with an `XSync` between injections. Two invariants keep the
input path safe: guaranteed release (no path leaves a key or button down —
chords are fully resolved before the first press, so a bad keysym can never
strand a modifier) and root-relative coordinates (window targeting is the
caller's pure `resolveTarget()`, clamped to the window's geometry). Keysym
names resolve via `XStringToKeysym` plus a small alias table
("ctrl" → `Control_L`, "super" → `Super_L`, …) because libX11's built-in
table lacks colloquial names; unresolvable names are an InvalidRequest.

**MIT-SHM capture.** `XShmGetImage` when the extension validates at open(),
plain `XGetImage` otherwise — decided once, reported, never switched
silently. PNG encoding via libpng with a hard size bound (oversize is an
error), capture identity via a native SHA-256 implementation. No external
crypto or PNG libraries are linked.

**Clipboard-based typing.** `typeText()` never synthesizes per-character
keysyms: it sets CLIPBOARD via `ClipboardService` and pastes with a resolved
`ctrl`+`v` chord. This is the §7.2 text-entry contract — Unicode-correct
arbitrary UTF-8 without a keysym-per-codepoint mapping, and it composes with
the same selection-owner machinery the clipboard tools use.

**Verified-or-unknown semantics.** The verifier (§10) distinguishes
REJECTED / DISPATCHED / EXECUTED / VERIFIED / FAILED / UNKNOWN, and the rule
is one-directional: a condition is *Verified* only after a full refresh AND
event pump shows evidence (window appeared/gone, focus changed, PNG decodes
at expected dimensions). Generic clicks and types with no semantic
postcondition are reported **Dispatched, never Verified** — "XTEST bytes went
out" is not success. `checkGrounding()` rejects coordinate actions whose
capture_id/revision no longer match current state when freshness is required.
Success is established by evidence, not assumed.

**Single-threaded, mutex-free.** The daemon is one event loop: one
connection at a time on the socket, one in-flight mutating action in the
coordinator (bounded spin wait, not condition variables), no `std::mutex`
anywhere in the tree. Concurrency is expressed as protocol semantics
(Busy), not locks.

**Strictness at every boundary.** Config rejects unknown keys at any level;
the app catalog rejects the whole file on any schema violation; tool params
are validated against native schemas with unknown keys rejected; every wire
length is validated before allocation. Missing config falls back to safe
defaults (approvals on); malformed config is an error, never a guess.