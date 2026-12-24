<!-- Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial -->

# TESTING.md — test suite guide and DoD evidence

Verified against `private/desktop` @ `3bd0671`, 2026-12-18: `make BUILD=build test`
exits 0 with all 12 test binaries reporting PASS.

## 1. Architecture

There is no external test framework. Every test is a **standalone C++20 binary**
built from `tests/<name>_test.cpp` (PLAN.md §16 conventions):

- **CHECK-style assertions** (`tests/test_common.hpp`): `CHECK` / `CHECK_EQ`
  *record* failures instead of aborting, so one run reports everything.
  `ddtest::finish()` prints `<name>: PASS` or `<name>: FAIL (n checks)` and
  returns the process exit code — the exit code is the verdict.
- **Scratch discipline**: per-test scratch directories live under `$DD_TEST_TMP`
  (set to `$(BUILD)/tmp` by `make test`), one subdirectory per test. No
  uncontrolled `/tmp` usage.
- **Test doubles**: `tests/test_i3_fake.hpp` provides `FakeI3Server`, a
  thread-backed Unix-socket server speaking the *real* i3 IPC protocol
  (COMMAND / GET_WORKSPACES / SUBSCRIBE / GET_TREE / GET_VERSION) with
  scripted replies and injectable events. i3 contract tests are therefore
  deterministic and need no real i3.

Build wiring lives in `mk/desktop.mk` (PLAN.md §15):

- `TEST_SRC := $(wildcard tests/*_test.cpp)` → `TEST_BINS` are
  `$(BUILD)/dd_<name>_tests`. **Adding a test is dropping a file in `tests/`;**
  the wildcard picks it up, no other registration needed.
- Each test links the same `DESKTOP_SRC` subsystem sources as the daemon,
  minus the daemon main — single-invocation whole-target links, no per-TU
  objects. Same flags as production: `-std=c++20 -Wall -Wextra -Werror`.
- `tests/fixture_xapp.cpp` is built as a separate fixture binary
  (`$(BUILD)/fixture_xapp`), not a test; `dd_integration_tests` declares it
  as a prerequisite and locates it next to its own executable (or via
  `$DD_FIXTURE`).

## 2. Test inventory

12 binaries, 12 sources. Every coverage claim below was read from the source,
not guessed.

| Binary | Source | Covers | Needs display? |
|---|---|---|---|
| `dd_app_catalog_tests` | `app_catalog_test.cpp` | AppCatalog strict parser (§8): valid manifests, args/comments handling, **23 invalid-manifest cases** each rejected with `InvalidRequest` + message and no partial acceptance, `loadFile` NotFound, and the real `deployment/applications/applications.yaml` must parse as-is with `terminal` enabled. | no (pure CPU) |
| `dd_capture_tests` | `capture_test.cpp` | X11Capture (§6, W1.2): SHA-256 vectors, `encodePng` round-trip decoded with libpng, PNG size bound; X11 capture (SHM backend) against a **private Xvfb on :95–:99**. | Xvfb (skips if absent) |
| `dd_client_tests` | `client_test.cpp` | DesktopClient end-to-end against an in-test fake desktopd over loopback UDS: happy roundtrip, error-envelope passthrough (`stale_session` → `ErrorCode::StaleSession`), error mapping (oversized length / non-JSON / bad envelope → `ProtocolError`; mid-frame EOF → `Disconnected`; silent server → `Timeout`), open failure. | no (UDS only) |
| `dd_clipboard_tests` | `clipboard_test.cpp` | ClipboardService (§7.2): selection set/get, timeout when no selection owner, cross-service selection requests — on a **private Xvfb :96**. | Xvfb (skips if absent) |
| `dd_config_tests` | `config_test.cpp` | DesktopConfig strict load (§4.3, §17): defaults, unknown-field rejection, full-config parse, file roundtrip, and `toJson`/`describe` **never leak secrets**. | no (pure CPU) |
| `dd_desktop_protocol_tests` | `desktop_protocol_test.cpp` | Wire framing + envelopes (§9.1): socketpair roundtrip, byte-by-byte reassembly, metadata/binary length limits rejected **before allocation**, truncated frames, ok/error response roundtrips, request parse + protocol-version rejection, error-frame construction. | no (pure CPU) |
| `dd_desktop_session_tests` | `desktop_session_test.cpp` | SessionSupervisor (§4.3) on display :98 in the scratch dir: startup must reach READY **or** a clean bounded failure (health=FAILED) within 20 s, and `stop()` must leave **zero children**. | Xvfb + i3 + xauth + dbus-daemon (skips if absent) |
| `dd_i3_ipc_tests` | `i3_ipc_test.cpp` | I3IpcClient against `FakeI3Server` (§5): frame encoding, reader partial/batched/bad-magic/oversized-length cases, event parsing; end-to-end GET_TREE / GET_WORKSPACES / GET_VERSION / COMMAND (success **and** `{"success":false}` → `CommandFailed`), subscribe + event pumps, connection-loss detection, subscriptions never survive reconnect; silent-listener timeout; connect failure → `NotReady`. | no (UDS only) |
| `dd_input_tests` | `input_test.cpp` | X11Input (§7): `resolveTarget` is pure and always runs; XTEST key/click/motion injection against a **private Xvfb :96**. | Xvfb (skips if absent) |
| `dd_integration_tests` | `integration_test.cpp` | **The end-to-end gate** (§16), one process mirroring `desktopd_main`: SessionSupervisor (Xvfb + i3 on probed private displays :80–:94, VNC off) → DesktopCore (i3 IPC, catalog, capture, XTEST) → DesktopServer on a scratch UDS → DesktopClient drives every action over the wire. Happy path: launch the counter fixture, wait for window, screenshot, focus, type, grounded click, counter redraw verified by **pixel diff** of the counter band, second click, scroll, close, no orphans. Failure paths: stale grounding → `stale_session`, unknown window → `not_found`, oversize capture limit → `protocol_error`, serialized concurrent requests, i3 crash → bounded restart → recovery, Xvfb crash with zero restart budget → FAILED, `stop()` reaps every child. | Xvfb + i3 + xauth + dbus-daemon + `fixture_xapp` |
| `dd_policy_tests` | `policy_test.cpp` | DesktopPolicy decision matrix (§17.5–17.10): approval modes, secret handling (deny reasons **never contain the secret text**), catalog checks, grounding requirements, protected-window close patterns (fragment substring matching), read-only/focus actions always allowed, check ordering. | no (pure CPU) |
| `dd_state_tests` | `state_test.cpp` | DesktopState (§5.1, §10): GET_TREE parsing with parent-relative rect accumulation (incl. floating nodes), revision idempotency, `findByTitle` ambiguity rules, snapshot construction. Pure in-memory trees. | no |

The integration fixture (`tests/fixture_xapp.cpp`) ships three modes —
`counter` (Button-1 increments a drawn integer), `echo` (typed text appended
to a drawn buffer), `hang` (ignores all input, for close-timeout tests) — and
a contract: window id written to `--window-id-file`, exits 0 when the file is
removed or on WM_DELETE_WINDOW / SIGTERM / SIGINT.

## 3. Commands

```bash
# Build daemon + all 12 test binaries (+ fixture_xapp)
make BUILD=build

# Full suite — runs every binary with DD_TEST_TMP=build/tmp,
# prints "== <binary>" then "<name>: PASS/FAIL"; non-zero exit on any failure
make BUILD=build test

# Single binary
make BUILD=build/build/dd_state_tests
DD_TEST_TMP=build/tmp ./build/dd_state_tests

# Wipe everything
make clean
```

`DD_TEST_TMP` is optional when running a binary by hand (scratch falls back to
`/tmp`), but the suite sets it so nothing escapes `build/tmp`.

## 4. DoD evidence

**Green means**: `make BUILD=build test` exits 0 and every one of the 12
binaries prints `<name>: PASS`. PLAN.md §20 is explicit that a checkbox
requires *test output, an observed runtime result or an independently
verifiable implementation fact* — the PASS lines are that output.

Recorded run, 2026-12-18, commit `3bd0671`: all 12 PASS, exit 0, including
the full integration gate (launch → screenshot → focus → type → grounded
clicks → pixel-diff counter verification → scroll → close, then the
stale/oversize/crash/restart failure suite; the run log shows the i3 crash →
restart → recovery and zero-budget Xvfb crash → FAILED sequences executing
for real).

**SKIP is not PASS.** The X-dependent tests print `SKIP` and exit 0 when a
required binary (Xvfb, i3, xauth, dbus-daemon) is missing, so a suite can be
"green" on a machine that ran almost nothing. On the reference host every
test actually ran — no SKIPs. Check the output, not just the exit code.

**Relationship to `deployment/scripts/smoke-test.sh`**: the two gates are
complementary, not redundant.

- `make test` runs on the host, needs no pod, and proves the *code* (framing,
  policy, IPC contract, full action pipeline against a nested Xvfb+i3).
- `smoke-test.sh` is the **P1 pod acceptance gate** (PLAN.md §13.4): run after
  `start-pod.sh`, it checks the *live deployment* — control socket present on
  the bind mount, Xvfb/i3/x11vnc alive in the container, `i3-msg get_tree`
  answers over the real IPC socket, VNC port 5900 reachable from the host.

A milestone is not done until the relevant gate is green: `make test` for
subsystem changes, smoke-test for anything touching the pod, image, or
session stack.

## 5. Display requirements

GUARDRAILS G1 applies to tests too: **the host i3 on :0 is never touched.**
No test connects to `:0`.

| Class | Tests | Display used |
|---|---|---|
| Pure unit (no X at all) | app_catalog, client, config, desktop_protocol, i3_ipc, policy, state | — (UDS sockets under scratch only) |
| Xvfb only | capture (:95–:99), clipboard (:96), input (:96) | private Xvfb spawned in-process, killed on exit; SKIP if Xvfb absent |
| Full stack | desktop_session (:98), integration (two probed displays from :80–:94) | real Xvfb + i3 + dbus via SessionSupervisor; SKIP if binaries missing or no free displays |

Display bands are partitioned so tests can run concurrently without
collision: integration probes :80–:94, the X-owning unit tests own the fixed
:95–:99, and :0 stays the operator's.