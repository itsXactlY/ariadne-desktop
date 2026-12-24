<!-- Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial -->

# ARCHITECTURE — ariadne-desktop

The pod-contained i3/X11 desktop that agents drive. One diagram, one module map,
one set of invariants. Companion docs: `OPERATIONS.md` (how to run it),
`DOODAD.md` (what it is for), `../GUARDRAILS.md` (what may never change).

## 1. System diagram

```
HOST (Garuda/Arch, X11, host i3 — NEVER touched, GUARDRAILS G1)
│
│  only interfaces:  podman CLI  +  bind mounts under
│                    ~/.local/share/ariadne-desktop/{home,workspace,run}
│                    +  TCP 127.0.0.1:5900 (VNC, loopback-only)
│
├── podman pod "ariadne-desktop"  (--userns=keep-id, pod-level)
│   │
│   ├── infra container          (namespace holder; publishes 127.0.0.1:5900→5900)
│   │
│   └── desktop-runtime          (--read-only rootfs, --cap-drop=ALL,
│        │                        no-new-privileges, --pids-limit=512,
│        │                        --memory=4g, --cpus=3, --shm-size=256m,
│        │                        tmpfs /tmp + /var/tmp)
│        │
│        │  bind mounts (persistent):
│        │    ~/.local/share/ariadne-desktop/home      → /home/ariadne
│        │    ~/.local/share/ariadne-desktop/workspace → /workspace
│        │    ~/.local/share/ariadne-desktop/run       → /run/ariadne  (0700)
│        │
│        └── desktopd  (PID 1 of the runtime; src/desktopd/desktopd_main.cpp)
│             │  supervises, restarts, and owns the whole display stack:
│             │
│             ├── Xvfb  :80            (virtual X server, shm 256m)
│             │     └── X11 unix socket /run/ariadne/X0-xvfb → host bind mount
│             ├── i3                        (WM; config: deployment/config/i3.config)
│             │     └── IPC socket announced via I3_SOCKET_PATH root-window property
│             │         (discovered natively by src/desktop/i3_ipc.cpp)
│             ├── x11vnc :5900  -localhost -viewonly -shared
│             │         -rfbauth /run/ariadne/vnc.passwd   (REQUIRED since wave 5;
│             │         without the file VNC is NOT started — §17.10)
│             └── user apps (xterm, …) from deployment/applications/applications.yaml
│
└── control plane (agent side, outside the pod):
      desktop client  ──unix──▶  /run/ariadne/desktop.sock  (0600, agent uid)
      VNC viewer      ──tcp──▶  127.0.0.1:5900   (human eyes only)
```

Two planes, strictly separated:

- **Control plane** (agents): `desktopd` control socket, §10 framed protocol,
  JSON tool calls. This is the *only* programmatic surface.
- **View plane** (humans): x11vnc on loopback, authenticated, view-only.
  Humans watch; they do not drive (input injection stays in the control plane).

## 2. Module map (`src/desktop/`, flat namespace `desktop`)

| Module | Role |
|---|---|
| `protocol.{h,cpp}` | §10 wire framing: 4-byte LE length prefix; opcodes `0x01`–`0x06` (hello, request, response, event, clipboard, screenshot). Size limits enforced here: 1 MiB JSON / 8 MiB bin / 8 MiB PNG. |
| `json.{h,cpp}` | Minimal JSON value model + serializer used by every layer. |
| `errors.{h,cpp}` | Error taxonomy incl. `CommandFailed`; every failure carries a code, never a bare string. |
| `config.{h,cpp}` | Runtime config load/validate (socket path, VNC port/enabled, app catalog, timeouts). |
| `session.{h,cpp}` | **SessionSupervisor**: spawn order Xvfb → i3 → x11vnc → apps; per-child `ChildHandle`, bounded restart policy, crash handling (`handleCrash`), kill strictly by own PID (`::kill(pid,…)` — the one sanctioned kill pattern; never name-based, GUARDRAILS G1.2). X11 cookie written to `<runtime_dir>/Xauthority`. |
| `i3_ipc.{h,cpp}` | Native i3 IPC client (verified against i3 4.25.1): magic `I3-IPC`, type 0 = COMMAND, payload magic `0xFFFFFFFF`, JSON body. Socket path discovered via `I3_SOCKET_PATH` root-window property. Commands: `GET_WORKSPACES`, `GET_TREE`, `FOCUS`, `MOVE`, … |
| `capture.{h,cpp}` | Screen capture path for the screenshot tool (PNG out, size-capped). |
| `clipboard.{h,cpp}` | Clipboard read/write via X selection; text flows only clipboard+ctrl+v (secret redaction: logs carry byte counts, never text). |
| `input.{h,cpp}` | Synthetic input injection (keys/pointer) into the pod's X server. |
| `app_catalog.{h,cpp}` | Application catalog from `applications.yaml`; **catalog-only argv — no shell ever** (§17). |
| `policy.{h,cpp}` | Tool-call policy: which tools exist, argument validation gates. |
| `tool_schema.{h,cpp}` | JSON-schema definitions of the §11 tools; strict validation against them. |
| `verifier.{h,cpp}` | Precondition/postcondition verification around tool execution. |
| `coordinator.{h,cpp}` | Sequencing/serialization of tool calls (backlog-4 bounded queue, configurable request timeout). |
| `core.{h,cpp}` | **DesktopCore** facade: owns session + i3 connection + tools; `setHandler` + `makeToolHandler` dispatch. |
| `server.{h,cpp}` | Unix-socket server: accept, §10 decode, dispatch to core, encode response. Socket 0600, unix-only. |
| `client.{h,cpp}` | Client library + CLI front-end for agents (incl. binary screenshot channel). |
| `state.{h,cpp}` | Session/state bookkeeping shared across modules. |

Entry point: `src/desktopd/desktopd_main.cpp` — config → session → core → server.

Tests (`tests/`, 14 binaries): protocol, config, session (covers the VNC-auth
path), i3_ipc (against `test_i3_fake.hpp`), client, capture, clipboard, input,
policy, state, app_catalog, plus `integration_test.cpp` (real pod e2e),
`fixture_xapp.cpp` (dummy X client) and `fixture_selftest.sh`.

## 3. Call path (one tool invocation)

```
agent ── §10 frame ──▶ server::dispatch ──▶ core ──▶ policy/schema validation
   ──▶ verifier precondition ──▶ coordinator (bounded queue)
   ──▶ session / i3_ipc / capture / clipboard / input   (pod-internal effects)
   ──▶ verifier postcondition ──▶ §10 response frame ──▶ agent
```

Failure contract: every hop returns coded errors (`errors.h`); a crash of any
child is absorbed by `SessionSupervisor` (restart per policy), never propagated
as a host-side failure. The host i3 is never in any path — structurally, not
by convention.

## 4. Invariants (enforced, see ../GUARDRAILS.md)

1. **Host i3/Xorg/x11vnc/Xvfb are never touched.** No `pkill`/`killall`
   anywhere in the repo (pre-commit grep audit); kills only by explicit PID of
   a process the repo spawned, inside the container PID namespace.
2. **Rootfs is read-only**; all writable paths are declared tmpfs/bind mounts.
3. **VNC is loopback-only and authenticated**; no `vnc.passwd` ⇒ no VNC.
4. **No shell, no free-form argv**: apps come from the catalog only.
5. **Persistent state survives pod restarts** by construction (bind mounts);
   ephemeral state lives in tmpfs and dies with the container.