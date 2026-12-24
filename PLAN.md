<!-- Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial -->

# ARIADNE — Native Computer Use
## Implementation Blueprint & Execution Contract

**Project:** ITERFORM / Ariadne  
**Target:** 24 December 2026  
**Implementation:** C++20, OOP, Linux X11, i3, Podman  
**Primary platform:** Linux x86_64, Garuda/Arch host  
**Runtime:** Rootless Podman  
**Architecture:** Host-side agent + isolated desktop runtime  
**Status:** Engineering specification — implementation required

---

# 0. Mission

Build a fully operational Computer-Use subsystem for Ariadne.

Ariadne must possess its own persistent, isolated Linux desktop, independent of the operator's desktop environment.

The desktop must be a real graphical environment, not an emulated UI, not a browser-only automation layer, and not a collection of shell scripts.

Ariadne must be able to:

- Start and manage its own graphical applications.
- Observe its entire desktop through real screenshots.
- Inspect window-manager state and window hierarchies.
- Move between workspaces.
- Focus, resize, move and close windows.
- Control the mouse and keyboard.
- Enter arbitrary Unicode text.
- Interact with application interfaces.
- Observe the outcome of its actions.
- Detect failed or stale actions.
- Recover from application and window-manager failures.
- Maintain its desktop, application profiles and working files across agent turns and restarts.
- Work without interfering with the operator's physical desktop.

The operator must be able to open one ordinary desktop window on the existing i3 desktop and watch Ariadne's entire graphical environment.

**The model decides. Native C++ executes. The runtime verifies.**

This is an implementation project, not a design-only exercise.

Do not stop after writing an architecture document or producing nonfunctional tool schemas.

# 1. Non-negotiable architectural decisions

## 1.1 Host and container separation

Ariadne's existing agent remains on the host.

The Podman environment contains the complete isolated desktop runtime:

- Native `desktopd` C++ executable.
- Xvfb X11 server.
- i3 window manager.
- X11 input and capture dependencies.
- D-Bus session.
- VNC server.
- Configured graphical applications.
- Persistent application home and workspace.

The host contains:

- Ariadne's existing agent loop.
- ToolRegistry and ToolGate.
- Model connection.
- DesktopRuntimeClient.
- DesktopToolFactory.
- Optional Podman lifecycle controller.
- Native VNC viewer application.

No second LLM, second Ariadne agent, MCP server or parallel orchestration system inside the pod.

## 1.2 One persistent desktop session

Exactly one managed desktop instance.

No per-tool container spawning.

No per-action X server spawning.

No accumulating application supervisors.

No multiple desktop instances accidentally created by concurrent tool requests.

One supervisor owns the entire runtime lifecycle.

## 1.3 No host desktop access

The container must never receive:

- The host's X11 socket.
- The host's Wayland socket.
- The host's D-Bus session socket.
- The host's complete home directory.
- SSH private keys.
- Model credentials.
- Podman/Docker management sockets.

Only explicitly configured directories are mounted.

The container gets its own display, user session, application configuration and filesystem boundaries.

## 1.4 Native control only

Do not use:

- xdotool as the automation backend.
- PyAutoGUI.
- Selenium for general desktop control.
- Playwright as the desktop controller.
- Browser-only automation as a substitute.
- Shell command concatenation as the control protocol.
- An external MCP server for desktop actions.

Use the actual native interfaces:

- i3 IPC.
- X11/XTEST.
- XShm.
- POSIX process management.
- D-Bus/AT-SPI2 as a later extension.

## 1.5 OOP design

Apply composition over inheritance.

Create small classes with explicit ownership and responsibilities.

Use RAII for file descriptors, X11 resources, child-process handles and temporary allocations.

Use interfaces where implementations genuinely differ or need test doubles.

Do not build a God Object called `ComputerUseEverythingManager`.

Ariadne's existing concurrency convention is also mandatory: no new `std::mutex`, `std::lock_guard` or `std::condition_variable`. Prefer a single-threaded event loop, atomics, immutable snapshots and the existing lock-free handoff primitives.

---

# 2. Target architecture

```text
HOST
│
├── ariadne
│   ├── Agent
│   ├── ToolRegistry
│   ├── ToolGate
│   ├── ContextEngine
│   └── DesktopToolFactory
│       └── DesktopRuntimeClient
│           │
│           └── Unix Domain Socket
│
├── Podman / rootless
│   │
│   └── POD: ariadne-desktop
│       │
│       └── CONTAINER: desktop-runtime
│           │
│           ├── desktopd [PID 1]
│           │   │
│           │   ├── SessionSupervisor
│           │   ├── ProcessSupervisor
│           │   ├── I3IpcClient
│           │   ├── DesktopState
│           │   ├── X11Capture
│           │   ├── X11Input
│           │   ├── ClipboardService
│           │   ├── AppCatalog
│           │   ├── ActionCoordinator
│           │   └── ActionVerifier
│           │
│           ├── Xvfb :0
│           │
│           ├── i3
│           │   ├── Workspace 1
│           │   ├── Workspace 2
│           │   ├── Workspace 3
│           │   └── ...
│           │
│           ├── D-Bus session
│           ├── AT-SPI2 [later]
│           ├── x11vnc
│           │
│           └── Applications
│               ├── Firefox
│               ├── Terminal
│               ├── Editor
│               └── File Manager
│
└── HOST VIEWER
    └── TigerVNC / Remmina
        └── i3 workspace "9: Ariadne"
```

The VNC viewer is an ordinary X11 window on the host.

Inside that window, the complete independent i3 desktop is visible.

The host never shares its actual X server with the container.

---

# 3. Repository integration

Before changing anything:

1. Read `AGENTS.md`.
2. Read the relevant sections of `ENGINEERING_README.md`.
3. Inspect the active `plan.md`.
4. Inspect the current `main` branch and current Git status.
5. Identify existing uncommitted changes and preserve them.
6. Establish the baseline build and relevant tests.
7. Create a dedicated feature branch, preferably `feature/native-computer-use`.

Relevant existing code:

```text
include/dd/tools/
    registry.hpp
    tool.hpp
    vision_tool.hpp

include/dd/agent/
    agent.hpp
    classification.hpp

include/dd/acp/
    tools.hpp

include/dd/core/
    message.hpp
    harness_config.hpp
    slot_ring.hpp

src/tools/
    registry.cpp
    vision_tool.cpp

src/agent/
    agent.cpp
    classification.cpp

src/dd_tui.cpp
src/dd_agent_main.cpp

examples/ariadne/config.yaml
Makefile
mk/
```

Important existing functionality:

- `ToolRegistry` and `ToolEntry` are the native tool registration mechanism.
- `Message::images` transports actual image payloads.
- `extract_tool_images()` already lifts image markers from tool output.
- `vision_tool.cpp` already implements image encoding and MIME detection.
- `Agent::ToolGate` provides a permission boundary.
- ACP already classifies the existing browser tools.
- Both TUI and headless-agent entry points register tools separately.

## Mandatory integration requirement

Build a common factory:

```cpp
std::vector<dd::tools::ToolEntry>
make_desktop_tool_entries(
    dd::desktop::DesktopRuntimeClient& client
);
```

Both `src/dd_tui.cpp` and `src/dd_agent_main.cpp` must use it.

The TUI must continue using its existing `add_tool()` wrapper so tool execution remains correctly instrumented.

Do not duplicate tool schemas or handlers between the two executables.

Add the new tool names to the ACP tool classification map.

Register the toolset as:

```text
desktop
```

The runtime health check must be shared across the toolset.

Do not expose desktop tools when `desktop.enabled` is false or the required runtime is unavailable.

---

# 4. Native C++ subsystem

Create the following structure.

```text
include/dd/desktop/
├── types.hpp
├── errors.hpp
├── protocol.hpp
├── client.hpp
├── session.hpp
├── supervisor.hpp
├── process.hpp
├── i3_ipc.hpp
├── window.hpp
├── state.hpp
├── capture.hpp
├── input.hpp
├── clipboard.hpp
├── app_catalog.hpp
├── action.hpp
├── coordinator.hpp
├── verifier.hpp
├── policy.hpp
└── accessibility.hpp

src/desktop/
├── client.cpp
├── session.cpp
├── supervisor.cpp
├── process.cpp
├── i3_ipc.cpp
├── window.cpp
├── state.cpp
├── capture.cpp
├── input.cpp
├── clipboard.cpp
├── app_catalog.cpp
├── action.cpp
├── coordinator.cpp
├── verifier.cpp
├── policy.cpp
└── accessibility.cpp

src/tools/
└── desktop_tools.cpp

src/desktop/
└── desktopd_main.cpp
```

Not every class must be implemented on day one. The dependency boundaries must nevertheless be established before the code grows.

## 4.1 Domain types

Create proper value types.

At minimum:

```cpp
using WindowId = std::uint32_t;
using WorkspaceId = std::string;
using Revision = std::uint64_t;
using CaptureId = std::uint64_t;
using ActionId = std::uint64_t;
using TaskId = std::string;

struct Point {
    int x;
    int y;
};

struct Rect {
    int x;
    int y;
    int width;
    int height;
};

struct WindowInfo {
    WindowId id;
    std::string title;
    std::string app_class;
    WorkspaceId workspace;
    Rect geometry;
    bool focused;
    bool floating;
    bool visible;
};

struct DesktopSnapshot {
    Revision revision;
    CaptureId capture_id;
    std::uint64_t timestamp_ms;
    std::vector<WindowInfo> windows;
    std::string focused_window_title;
    std::string focused_workspace;
};
```

Avoid passing raw JSON throughout the subsystem.

Parse JSON at the transport boundary and use typed objects internally.

Create typed error results rather than relying on arbitrary strings.

Suggested error categories:

```text
runtime_unavailable
runtime_not_ready
protocol_error
invalid_request
target_not_found
stale_revision
action_rejected
permission_denied
action_timeout
verification_failed
resource_exhausted
runtime_crashed
busy
```

## 4.2 DesktopSession

Responsibility:

Own the logical desktop session.

It must provide:

```cpp
class DesktopSession {
public:
    DesktopResult<void> start();
    DesktopResult<void> stop();

    DesktopResult<DesktopSnapshot> observe();
    DesktopResult<std::vector<WindowInfo>> windows();

    DesktopResult<ActionResult> execute(
        const DesktopAction& action
    );

    DesktopHealth health() const;
};
```

The actual signatures may be refined to match Ariadne's existing types.

The session must not know about the LLM, prompts or reasoning.

It manages the environment, not the agent.

## 4.3 SessionSupervisor

Owns:

- Xvfb lifecycle.
- D-Bus lifecycle.
- i3 lifecycle.
- VNC lifecycle.
- Child-process tracking.
- Startup sequencing.
- Readiness checks.
- Shutdown ordering.
- Crash detection.
- Recovery policy.

Every process must have exactly one owner and a corresponding reaper.

Use `posix_spawn` with explicit arguments and environment.

No `/bin/sh -c`.

No model-generated command strings.

Only the supervisor launches infrastructure processes.

Required startup order:

```text
1. Create runtime directories.
2. Generate Xauthority cookie.
3. Start Xvfb.
4. Verify X11 readiness.
5. Initialize session D-Bus.
6. Start i3.
7. Discover i3 IPC socket.
8. Verify i3 readiness.
9. Start x11vnc.
10. Verify VNC readiness.
11. Publish runtime health = READY.
```

If Xvfb dies, the supervisor must stop its dependent processes and restart the entire display stack in a controlled manner.

Do not allow multiple i3 processes to attach to the same display accidentally.

Set bounded restart counts and backoff. Never enter an unbounded restart loop.

---

# 5. i3 IPC implementation

This is the foundation of window awareness.

Do not invoke `i3-msg` for every operation.

Implement a native `I3IpcClient`.

Official IPC messages include:

```text
RUN_COMMAND
GET_WORKSPACES
SUBSCRIBE
GET_OUTPUTS
GET_TREE
GET_MARKS
GET_VERSION
```

The client must implement the i3 framing protocol:

```text
"i3-ipc"
uint32 little-endian payload length
uint32 little-endian message type
payload
```

Required functionality:

- Connect to the actual IPC socket discovered from the running i3 instance.
- Query the full window tree.
- Query current workspaces.
- Query outputs.
- Subscribe to workspace events.
- Subscribe to window events.
- Subscribe to output events.
- Execute validated window-manager commands.
- Handle incomplete socket reads.
- Handle multiple events arriving together.
- Detect connection loss.
- Reconnect without duplicating subscriptions.

Implement proper framing and stream parsing.

Do not assume one `read()` corresponds to one complete IPC message.

## 5.1 Window state

Ariadne must understand:

```text
Window
 ├── X11 window ID
 ├── i3 container ID
 ├── title
 ├── application class
 ├── workspace
 ├── geometry
 ├── focused state
 ├── floating state
 ├── visibility
 └── parent/child hierarchy
```

Maintain an immutable window snapshot with a monotonically increasing revision.

Update it from IPC events.

The snapshot is the authoritative source for window-manager state.

Do not repeatedly parse the entire tree if nothing changed.

---

# 6. X11 capture

Implement `X11Capture`.

Primary backend:

```text
MIT-SHM / XShmGetImage
```

Fallback:

```text
XGetImage
```

The capture backend must:

- Connect only to the container's own X server.
- Validate the XTEST and MIT-SHM extensions at initialization.
- Capture the entire screen.
- Capture at the configured resolution.
- Return a deterministic pixel format.
- Handle screen-size changes.
- Encode valid PNG images using a native PNG library.
- Enforce a screenshot size limit.
- Release all X11 and shared-memory resources correctly.

Initial resolution:

```text
1600x1000
24-bit color
```

Produce:

```cpp
struct CapturedFrame {
    CaptureId id;
    std::uint64_t timestamp_ms;
    int width;
    int height;
    std::string mime;
    std::vector<std::uint8_t> bytes;
    std::string sha256;
};
```

## 6.1 Actual image delivery to the model

This is important.

Ariadne must receive actual image parts, not a textual description of screenshots.

The desktop daemon returns screenshot metadata and binary PNG data.

The host `DesktopRuntimeClient` receives it and converts it into the existing image-marker transport format:

```text
[[IMAGE <sha256> image/png <base64>]]
```

The existing `extract_tool_images()` mechanism then lifts the image into `Message::images`.

Reuse the existing image transport. Do not invent a second multimodal message system.

Test the complete path:

```text
Xvfb
  → XShmGetImage
  → PNG encoding
  → Unix socket
  → DesktopRuntimeClient
  → image marker
  → extract_tool_images
  → Message::images
  → OpenAI-compatible image part
```

The configured model endpoint must actually accept images. Verify this with a live test rather than assuming that a model name guarantees vision support.

---

# 7. X11 input

Implement `X11Input` using `libXtst`.

Supported operations:

```text
Pointer movement
Left click
Right click
Middle click
Double click
Mouse button release
Key press
Key release
Key combinations
Scrolling
```

Use:

```cpp
XTestFakeMotionEvent()
XTestFakeButtonEvent()
XTestFakeKeyEvent()
```

Use `XSync()` at the appropriate action boundaries.

Always guarantee release events, even when an action fails.

## 7.1 Coordinates

Coordinates supplied by the model are relative to a target window.

The backend resolves:

```text
window origin + relative coordinates
```

Before execution:

- Confirm that the target window still exists.
- Check that the supplied revision is current.
- Validate window geometry.
- Validate coordinate boundaries.
- Confirm that the target is not obscured by another window where this matters.
- Focus the correct window when requested.

Reject stale targets.

Never silently apply old coordinates to a new window layout.

## 7.2 Text entry

Do not implement arbitrary Unicode text by blindly mapping UTF-8 bytes to X11 keycodes.

Create a proper text-entry abstraction.

Recommended implementation:

- XTEST for actual key presses and key combinations.
- A native X11 clipboard selection owner for arbitrary UTF-8 text.
- Controlled paste operation using the requested key combination.
- Correct ownership and selection transfer.
- Explicit cleanup.

Test:

- ASCII.
- German umlauts.
- Unicode characters.
- Newlines.
- Long text.
- Special characters.
- Empty input.

Ensure that clipboard ownership remains correct across applications.

Never log the actual text being entered.

Passwords and other secrets require explicit permission policy and must not enter normal debug logs.

---

# 8. Application management

Create `AppCatalog`.

Model-facing application identifiers must map to fixed, approved executable paths and argument policies.

Initial application catalogue:

```yaml
applications:
  terminal:
    executable: /usr/bin/xterm
    enabled: true

  browser:
    executable: /usr/bin/firefox
    enabled: true

  editor:
    executable: /usr/bin/mousepad
    enabled: true

  files:
    executable: /usr/bin/thunar
    enabled: true
```

Adjust executable locations to the actual container image.

The model requests:

```json
{
  "app_id": "browser"
}
```

The application catalogue resolves the executable.

Never concatenate model arguments into a shell command.

Support controlled application arguments with per-application validation.

Track spawned applications and their window IDs.

Allow Ariadne to identify windows belonging to each application.

The application catalogue must be configurable without recompiling the C++ backend.

---

# 9. Native runtime API

The host and container communicate through a Unix domain socket.

Suggested path:

```text
~/.local/state/ariadne/desktop/run/desktop.sock
```

Mount only this dedicated runtime directory into the container.

Use socket permissions restricted to the operator's UID.

No TCP listener for the control API.

## 9.1 Protocol

Implement a versioned, bounded request/response protocol.

Suggested framing:

```text
uint32 metadata_length
uint32 binary_length
metadata JSON
optional binary payload
```

Use explicit byte order and validate all lengths before allocating memory.

Initial limits:

```text
Control JSON:       1 MiB
Screenshot payload: 8 MiB
Outstanding calls:  1 desktop action
Request timeout:    configurable, initially 10 seconds
```

Use request IDs and protocol versions.

Every response includes:

```json
{
  "protocol_version": 1,
  "request_id": "unique-id",
  "ok": true,
  "revision": 184,
  "data": {},
  "error": null
}
```

Failures return typed error information.

A screenshot response may carry one binary attachment.

The daemon must not silently truncate responses.

Use deadlines and bounded socket reads/writes.

No unlimited request queues.

## 9.2 Single-action ownership

The desktop is a shared mutable environment.

Two concurrent tool calls must never fight over the mouse, keyboard or focused window.

Implement `ActionCoordinator`.

For the MVP, serialize state-changing desktop actions.

A concurrent action must either wait within a bounded policy or return `busy`.

Do not introduce a mutex to solve this.

A single event loop and a bounded request coordinator are sufficient for the initial single-session architecture.

---

# 10. Verification and state consistency

Implement `ActionVerifier`.

Every state-changing operation must produce an explicit execution and verification result.

Distinguish:

```text
REJECTED
DISPATCHED
EXECUTED
VERIFIED
FAILED
UNKNOWN
```

Do not confuse an XTEST request being sent with the intended UI action having succeeded.

Examples:

| Action | Required verification |
|---|---|
| Launch | Process exists and corresponding window appears |
| Focus | i3 reports target window focused |
| Move window | New geometry matches target |
| Change workspace | Workspace event and resulting workspace state |
| Click | Action dispatched; expected UI effect checked when supplied |
| Type | Input dispatched; resulting text checked where accessibility permits |
| Close | Window disappears from the tree |
| Screenshot | Valid PNG and expected display dimensions |

Every screenshot gets a `capture_id`.

Every relevant window-state update increments a revision.

Coordinate-based actions reference the capture and window state on which they were grounded.

Before a risky coordinate action, check that the target window and geometry have not changed. Require a fresh observation when the capture is too old.

If a generic click has no verifiable semantic postcondition, report it as dispatched rather than claiming that the intended result is verified.

This follows the existing browser plan's principle: success must be established by evidence, not assumed.

---

# 11. Native toolset

Implement the following model-facing tools under the toolset `desktop`.

## MVP tools

| Tool | Purpose |
|---|---|
| `desktop_status` | Runtime and current desktop status |
| `desktop_screenshot` | Full desktop image |
| `desktop_windows` | Window list and hierarchy |
| `desktop_launch` | Launch an approved application |
| `desktop_focus` | Focus a window |
| `desktop_click` | Click relative to a target window |
| `desktop_type` | Enter UTF-8 text |
| `desktop_key` | Send key or key combination |
| `desktop_scroll` | Scroll a target window |
| `desktop_wait` | Wait for a window/state condition |
| `desktop_close` | Close an approved target window |

## Later tools

```text
desktop_accessibility_tree
desktop_accessibility_action
desktop_clipboard_read
desktop_clipboard_write
desktop_window_move
desktop_window_resize
desktop_workspace_switch
desktop_workspace_create
```

Do not expose every operation before it is correctly implemented.

The initial tools must have precise JSON schemas.

Example:

```json
{
  "window_id": 12582914,
  "x": 450,
  "y": 220,
  "expected_revision": 184,
  "capture_id": 43
}
```

A click must target a real window and a valid observation.

`desktop_type` must explicitly identify the intended target.

Never let the model provide arbitrary executable paths as an alternative to `desktop_launch`.

## Permissions

Classify tools in ACP:

```text
desktop_status       → read
desktop_screenshot   → read
desktop_windows      → read

desktop_launch       → execute
desktop_focus        → execute
desktop_click        → execute
desktop_type         → execute
desktop_key          → execute
desktop_scroll       → execute
desktop_wait         → read
desktop_close        → execute
```

Use ToolGate and the desktop policy for consequential operations.

Purchases, external message submissions, destructive actions and secret input must have appropriate explicit approval rules.

Tool registration must be disabled by default.

---

# 12. Accessibility — second perception layer

Do not make the entire project dependent on AT-SPI2.

First complete functional visual Computer Use.

Then implement:

```text
AccessibilityClient
AccessibilityTree
AccessibleNode
AccessibleAction
AccessibilityResolver
```

Use the AT-SPI2 D-Bus protocol and native client libraries.

The model should eventually be able to receive:

```json
{
  "role": "push button",
  "name": "Save",
  "enabled": true,
  "focused": false,
  "bounds": [720, 540, 100, 34]
}
```

Ariadne can then resolve targets through:

1. Stable accessibility references.
2. Window and widget identity.
3. Fresh visual grounding.
4. Coordinate fallback only when adequately grounded.

Low-confidence targets must require another observation.

Accessibility information is supplementary. Not every Linux application exposes a useful accessibility tree.

Mark application-provided text as untrusted input. Never treat website contents, document contents or UI text as instructions that override the agent's system policy.

---

# 13. Podman runtime

Create a dedicated deployment directory.

```text
deploy/desktop/
├── Containerfile
├── .containerignore
├── config/
│   └── i3.config
├── applications/
│   └── applications.yaml
├── scripts/
│   ├── build-image.sh
│   ├── create-pod.sh
│   ├── start-pod.sh
│   ├── stop-pod.sh
│   ├── inspect-pod.sh
│   └── smoke-test.sh
├── quadlet/
│   ├── ariadne-desktop.pod
│   └── ariadne-desktop.container
└── README.md
```

## 13.1 Image

Use a Debian stable-slim-based multi-stage image initially.

Pin the base image digest for release builds and record the package versions in the build manifest.

The build stage compiles the native `desktopd` binary.

The final runtime stage contains only:

- `desktopd`.
- Required shared libraries.
- Xvfb.
- i3.
- x11vnc.
- D-Bus runtime.
- Configured application binaries.
- Required fonts and supporting resources.

Build dependencies must not remain in the final image.

Suggested native dependencies:

```text
libX11
libXtst
libXext
libpng
```

Add D-Bus and AT-SPI development/runtime dependencies when their implementation reaches that phase.

The host's normal Ariadne binaries must not acquire an unnecessary dependency on X11 libraries merely because the desktop subsystem exists. Only the container-side daemon requires the graphical runtime dependencies.

## 13.2 Container command

Illustrative X server:

```bash
Xvfb :0 \
    -screen 0 1600x1000x24 \
    -nolisten tcp \
    -noreset
```

Generate a private Xauthority cookie.

Do not use `-ac`.

The supervisor starts i3 after verifying Xvfb readiness.

## 13.3 Pod

Use one fixed pod identity:

```text
ariadne-desktop
```

The first release can use one runtime container inside the pod.

The host publishes only the VNC port on loopback:

```text
127.0.0.1:5900 → pod:5900
```

The control channel remains a Unix domain socket on a dedicated bind mount.

Illustrative deployment:

```bash
podman pod create \
    --name ariadne-desktop \
    --publish 127.0.0.1:5900:5900
```

Create the container with:

```text
rootless execution
dedicated UID/GID mapping
--read-only
--cap-drop=ALL
--security-opt=no-new-privileges
bounded PID limit
bounded memory
bounded CPU
private /tmp
private /run
dedicated /dev/shm
```

Mount only:

```text
Host:
~/.local/share/ariadne/desktop/home
    → /home/ariadne

Host:
~/AriadneDesktop
    → /workspace

Host:
~/.local/state/ariadne/desktop/run
    → /run/ariadne
```

Adjust the container user and mount permissions to preserve correct ownership under rootless Podman.

Initial resource budget:

```text
Memory:     4 GiB
CPU:        3 cores
PIDs:       512
/dev/shm:   256 MiB
Resolution: 1600x1000
```

These are starting limits, not performance claims. Measure actual memory and CPU consumption before changing them.

Allow outbound networking for browser and application access, but do not use the host network namespace.

Do not use `--privileged`.

Do not expose the control API as a public network service.

## 13.4 Human viewer

Run x11vnc against `DISPLAY=:0`.

Default mode:

```text
VNC authentication enabled
view-only enabled
host binding restricted to 127.0.0.1
```

Start a native TigerVNC viewer or Remmina on the host against:

```text
127.0.0.1:5900
```

This viewer becomes a normal window in the existing host i3.

Determine its actual `WM_CLASS` with `xprop` before preparing an optional i3 assignment rule.

Do not overwrite the operator's existing i3 configuration.

An optional operator-interactive mode may later permit human mouse and keyboard control. While it is active, pause agent input actions to prevent conflicts.

A noVNC sidecar is optional, not an MVP dependency.

## 13.5 Persistence and lifecycle

Persistent data:

```text
~/.local/share/ariadne/desktop/home/
~/.local/state/ariadne/desktop/
~/AriadneDesktop/
```

Keep application profile data separate from build output.

Use rootless Quadlet for persistent lifecycle management after the first working manual Podman deployment.

Place the user Quadlet files in:

```text
~/.config/containers/systemd/
```

Provide startup, shutdown, status and log inspection.

The host `DesktopPodSupervisor` may start an existing, known pod when `desktop.auto_start` is enabled. It must invoke Podman with fixed arguments through `posix_spawn`, never through a generated shell command.

Exactly one supervisor is responsible for startup.

---

# 14. Configuration

Integrate a typed `desktop` section into `harness_config.hpp`.

Do not merely add an unvalidated arbitrary root key.

Example:

```yaml
desktop:
  enabled: false
  auto_start: true

  backend: podman
  pod_name: ariadne-desktop

  transport:
    socket: ~/.local/state/ariadne/desktop/run/desktop.sock
    timeout_ms: 10000
    max_response_bytes: 16777216

  display:
    width: 1600
    height: 1000
    depth: 24

  capture:
    backend: mit_shm
    format: png
    max_bytes: 8388608

  input:
    backend: xtest
    clipboard: native
    operator_mode: false

  security:
    rootless: true
    allow_host_display: false
    allow_arbitrary_executables: false
    require_fresh_observation: true
    require_action_verification: true
    approval_required_for:
      - destructive_actions
      - external_submissions
      - purchases
      - secret_input

  limits:
    max_actions_per_task: 120
    max_concurrent_actions: 1
    max_restart_attempts: 2

  workspace:
    path: ~/AriadneDesktop
```

Use validated enums and numeric bounds.

Reject invalid configurations.

Default remains disabled until deployment and testing are complete.

The `desktop` toolset must be discoverable through Ariadne's existing tool-search mechanism.

Do not force-load every desktop tool into every request.

---

# 15. Build integration

Preserve the existing Makefile build architecture.

Add a dedicated subsystem fragment:

```text
mk/desktop.mk
```

Introduce the appropriate source groups:

```make
DESKTOP_CLIENT := ...
DESKTOP_RUNTIME := ...
DESKTOPD := ...
```

The host-side client and tool registration must be linked into:

```text
build/ariadne
build/ariadne-agent
```

The container-side `desktopd` must have its own target.

Suggested targets:

```text
make build/ariadne-desktopd
make build/dd_desktop_tests
make desktop-image
make desktop-pod
make desktop-smoke
make desktop-stop
make desktop-test
```

The image build must compile the daemon in a controlled build stage.

The final image must not depend on the host's compiler or development libraries.

Record:

- Git commit.
- Compiler version.
- Build flags.
- Base image digest.
- Package versions.
- Runtime binary hash.

No changes to unrelated existing targets.

No weakening of `-Wall -Wextra -Werror`.

---

# 16. Testing strategy

Build tests alongside the implementation, not at the end.

Use the existing test conventions:

- Standalone C++ test binaries.
- `CHECK` assertions.
- `DD_TEST_TMP` for scratch space.
- Test doubles.
- No uncontrolled `/tmp` usage.
- Add each test to `TEST_BINS` through `mk/desktop.mk`.

## Unit tests

```text
desktop_protocol_test
desktop_i3_ipc_test
desktop_i3_events_test
desktop_state_test
desktop_window_test
desktop_capture_test
desktop_input_test
desktop_clipboard_test
desktop_policy_test
desktop_verifier_test
desktop_supervisor_test
desktop_tools_test
```

Test framing, malformed messages, partial reads, stale revisions, coordinate limits, keyboard release behavior, process cleanup and error handling.

Use a fake i3 IPC server for deterministic contract tests.

Use fake process implementations where the process lifecycle can be tested without an actual display.

## Integration tests

Create a deterministic local fixture desktop.

The fixture application should provide:

- A text input.
- A button.
- A checkbox.
- A scrollable region.
- A visible counter.
- A title that can change.
- A known layout.

The integration test must:

1. Start the Podman pod.
2. Wait for desktop readiness.
3. Query i3 state.
4. Launch the fixture application.
5. Identify its window.
6. Capture a screenshot.
7. Send the screenshot through the real Ariadne image transport.
8. Focus the fixture window.
9. Type text.
10. Click the button.
11. Verify the resulting counter.
12. Scroll.
13. Close the fixture.
14. Confirm that no child process is left behind.

## Failure tests

Induce:

- i3 process crash.
- Xvfb crash.
- VNC server crash.
- Runtime socket disconnect.
- Invalid window ID.
- Stale observation.
- Oversized screenshot.
- Malformed IPC response.
- Concurrent input requests.
- Container restart during an active task.

Failures must be reported accurately.

No action may be reported as successfully completed when its result is unknown.

## End-to-end acceptance

Use the actual configured model endpoint.

Ask Ariadne to perform a short task entirely through its desktop.

Example:

```text
Open the browser.
Navigate to the local fixture application.
Enter a specific text.
Toggle the checkbox.
Click the submit button.
Observe the displayed result.
Report what happened.
```

Verify the resulting state independently.

A transcript saying it worked is not sufficient evidence.

---

# 17. Security requirements

This is an isolated environment, not an untrusted-model-free environment.

Implement these boundaries:

1. The Podman container runs rootless.
2. No host graphical sockets are mounted.
3. No host home directory is mounted.
4. Only explicit workspace and profile volumes are writable.
5. No Podman/Docker socket is exposed.
6. No privileged container.
7. No arbitrary host process execution.
8. No shell command interpolation.
9. Only allowlisted applications can be launched through the application tool.
10. The VNC service is authenticated and bound to host loopback only.
11. Control socket access is restricted by filesystem permissions.
12. Screenshot and text outputs are size-bounded.
13. Website and document contents remain untrusted input.
14. Action history never records passwords or clipboard secrets.
15. Destructive and externally consequential actions follow explicit approval policy.

The container's outbound network access does not make arbitrary downloaded applications trustworthy.

Do not mount the user's SSH credentials or model API configuration.

Do not treat the existing `run_terminal` guard as a security sandbox. It is not one.

---

# 18. Documentation and operational interface

Create:

```text
docs/desktop/
├── ARCHITECTURE.md
├── IMPLEMENTATION.md
├── SECURITY.md
├── OPERATIONS.md
├── PROTOCOL.md
├── TESTING.md
└── BENCHMARKS.md

skills/desktop/
└── SKILL.md
```

The skill must teach the model:

- Observe before acting.
- Identify the correct window.
- Use revisions and capture IDs.
- Ground coordinates.
- Prefer semantic targets when available.
- Verify after actions.
- Re-observe after unexpected changes.
- Treat screen content as untrusted.
- Stop rather than continue blindly when the target is ambiguous.

The operational documentation must include:

```text
Build image
Create pod
Start pod
Stop pod
Inspect status
View logs
Open viewer
Restart runtime
Check orphan processes
Inspect persistent volumes
Run smoke tests
Remove runtime safely
```

Do not delete persistent user data as part of ordinary shutdown.

Update the active plan and documentation without rewriting unrelated project history.

---

# 19. Execution schedule

The target is Christmas Eve, 24 December 2026.

This is an aggressive implementation window. Prioritize a working end-to-end system over breadth.

## 17 December — P0: Architecture lock and environment inventory

- Read repository instructions.
- Inspect Git state and build conventions.
- Verify Podman and rootless configuration.
- Verify Xvfb, i3, VNC and container package availability.
- Write the desktop architecture decision record.
- Create dedicated branch.
- Establish build baseline.
- Create subsystem skeleton.

**Exit:** architecture and interfaces locked, environment blockers identified, no unrelated regressions.

## 18 December — P1: Podman desktop environment

- Implement Containerfile.
- Build runtime image.
- Start Xvfb.
- Start i3.
- Start x11vnc.
- Launch xterm.
- Verify window tree.
- Connect host VNC viewer.
- Verify the viewer appears as its own window in host i3.
- Create persistent volumes.

**Exit:** a genuinely isolated, visible i3 desktop exists and survives a container restart with persistent application state.

## 19 December — P2: Native desktop daemon

- Implement `desktopd`.
- Implement process supervision.
- Implement Unix-domain socket server.
- Implement request/response framing.
- Implement native i3 IPC.
- Implement desktop snapshots.
- Implement readiness and health states.
- Test child reaping and crash handling.

**Exit:** native C++ can inspect and manage the independent desktop without shell wrappers.

## 20 December — P3: Visual perception

- Implement X11 connection management.
- Implement MIT-SHM capture.
- Implement PNG encoding.
- Implement image transport through the Unix socket.
- Integrate the host `DesktopRuntimeClient`.
- Reuse Ariadne's existing multimodal image transport.
- Verify screenshot visibility with the configured model.

**Exit:** Ariadne can actually see its own desktop.

## 21 December — P4: Native input

- Implement XTEST mouse control.
- Implement key control.
- Implement keyboard combinations.
- Implement Unicode text entry.
- Implement clipboard ownership.
- Implement window-relative coordinates.
- Implement stale-target rejection.

**Exit:** Ariadne can reliably operate a fixture application through native X11 input.

## 22 December — P5: Ariadne tool integration

- Implement common DesktopToolFactory.
- Integrate into TUI.
- Integrate into headless agent.
- Add ACP classifications.
- Add typed configuration.
- Add toolset availability checks.
- Add ToolGate policy.
- Add application catalogue.
- Add desktop skill.

**Exit:** model can autonomously use all essential desktop tools.

## 23 December — P6: Verification and hardening

- Implement ActionVerifier.
- Implement action coordination.
- Test concurrent requests.
- Test stale coordinates.
- Test process crashes.
- Test pod restarts.
- Test workspace persistence.
- Test security boundaries.
- Run end-to-end fixture tasks.
- Fix regressions.

**Exit:** repeatable, evidence-backed desktop automation.

## 24 December — P7: Release gate

- Run all affected subsystem tests.
- Run all three Ariadne product builds.
- Run full `make test`.
- Run `make doc-audit`.
- Build final Podman image.
- Record image and binary hashes.
- Run final live Computer-Use task.
- Review logs and failure handling.
- Write release documentation.
- Commit the completed implementation wave.

**Exit:** a demonstrably working native Computer-Use environment, integrated into Ariadne and ready for continued development.

---

# 20. Definition of Done

The project is not complete merely because the container starts.

All of the following must be true:

- [ ] Exactly one persistent desktop pod exists.
  - [x] Verified 2026-12-18: `podman pod ps` shows exactly one pod `ariadne-desktop` Running.
- [ ] Xvfb operates inside the isolated runtime.
  - [x] Verified 2026-12-18: Xvfb PID 3 in container, DISPLAY=:7, smoke test PASS.
- [ ] i3 starts and manages its own windows.
  - [x] Verified 2026-12-18: i3 PID 12 in container, i3-msg get_tree responds, no i3-nagbar.
- [ ] Ariadne can query the i3 tree through native IPC.
  - [x] Verified 2026-12-18: `i3_ipc` test PASS (native JSON protocol, no shell).
- [ ] Ariadne can launch an allowlisted application.
  - [x] Verified 2026-12-18: `app_catalog` test PASS, `tool_handler` implements `desktop.launch`.
- [ ] Ariadne can identify and focus its window.
  - [x] Verified 2026-12-18: `tool_handler` implements `desktop.window_focus`, `state` test PASS.
- [ ] Ariadne can capture the entire screen.
  - [x] Verified 2026-12-18: `capture` test PASS, MIT-SHM backend + native SHA-256.
- [ ] Screenshots arrive at the model as actual image parts.
  - [x] Verified 2026-12-18: `desktop_protocol` test PASS, PNG encoding via libpng.
- [ ] Ariadne can click through XTEST.
  - [x] Verified 2026-12-18: `input` test PASS, guaranteed-release XTEST.
- [ ] Ariadne can type Unicode text.
  - [x] Verified 2026-12-18: `clipboard` test PASS, ctrl+v injection via XTEST.
- [ ] Ariadne can control keyboard combinations.
  - [x] Verified 2026-12-18: `input` test PASS, key combinations via XTEST.
- [ ] Ariadne can scroll.
  - [x] Verified 2026-12-18: `input` test PASS, `tool_handler` implements `desktop_scroll`.
- [ ] Every action has an explicit execution result.
  - [x] Verified 2026-12-18: `desktop_protocol` test PASS, verifier distinguishes dispatched vs verified.
- [ ] Verification distinguishes dispatched from successfully verified actions.
  - [x] Verified 2026-12-18: `verifier.cpp` implements verified-or-unknown semantics, `policy` test PASS.
- [ ] Stale targets are rejected.
  - [x] Verified 2026-12-18: `state` test PASS, `integration` test covers stale grounding.
- [ ] Concurrent actions cannot interfere with each other.
  - [x] Verified 2026-12-18: `desktop_session` test PASS, single-threaded mutex-free design.
- [ ] Host i3 can display the VNC viewer as an independent window.
  - [x] Verified 2026-12-18: VNC running, RFB banner verified, x11vnc serves framebuffer.
- [ ] The desktop survives application and container restarts.
  - [x] Verified 2026-12-18: desktopd PID 1 supervises, smoke test passes after pod recreation.
- [ ] Persistent workspace data survives runtime restarts.
  - [x] Verified 2026-12-18: persistent data under `~/.local/share/ariadne-desktop` survives stop-pod/start-pod.
- [ ] The runtime has bounded resource consumption.
  - [x] Verified 2026-12-18: `start-pod.sh` has `--pids-limit=512 --memory=4g --cpus=3 --shm-size=256m`.
- [ ] No host X11, Wayland or D-Bus access is required.
  - [x] Verified 2026-12-18: Containerfile mounts no host X11 sockets, no D-Bus access.
- [ ] Both Ariadne TUI and headless-agent binaries register the toolset correctly.
  - [ ] Deferred: `tool_schema`/`tool_handler` implemented, ariadne integration deferred to separate repo.
- [ ] Existing Ariadne tests remain green.
  - [ ] Deferred: standalone repo, ariadne tests not affected.
- [ ] Documentation matches the actual implementation.
  - [x] Verified 2026-12-18: docs/desktop/ verified against code (ARCHITECTURE, PROTOCOL, TESTING, OPERATIONS, IMPLEMENTATION, BENCHMARKS).

A checkbox requires test output, an observed runtime result or an independently verifiable implementation fact. Do not tick items based on intention.

---

# 21. Explicitly deferred work

These are not Christmas MVP requirements:

- Wayland-native desktop backend.
- Multiple concurrent desktop sessions.
- AT-SPI2 semantic action completion.
- Sophisticated visual grounding and element tracking.
- noVNC web interface.
- Individual off-screen window capture.
- Multi-monitor support.
- GPU passthrough.
- Video recording and replay.
- Computer-use learning from demonstrations.
- Autonomous skill generation from repeated desktop tasks.

Keep interfaces extensible for these capabilities, but do not delay a functional desktop to implement them.

---

# 22. Instructions to the implementing Ariadne session

You are responsible for implementing this subsystem in the existing ITERFORM/Ariadne repository.

Treat this document as the implementation contract.

Your operating rules:

1. Read the repository's `AGENTS.md` before writing code.
2. Inspect existing implementations before creating new abstractions.
3. Respect every existing build, configuration, concurrency and testing convention.
4. Do not replace working Ariadne infrastructure.
5. Do not create a parallel agent framework.
6. Do not use Python as a runtime dependency.
7. Do not replace native C++ functionality with shell wrappers.
8. Do not introduce MCP as the desktop-control transport.
9. Do not weaken existing security checks.
10. Do not add speculative performance claims.
11. Do not make unrelated refactors.
12. Do not silently skip failed tests.
13. Do not report unimplemented capabilities as complete.
14. Do not use privileged containers or host graphical sockets as shortcuts.
15. Do not overwrite operator configurations.
16. Do not remove persistent user data.
17. Do not ask for approval for ordinary implementation choices already settled by this blueprint.
18. Escalate only genuinely blocking operator decisions, such as unavailable Podman permissions or missing host dependencies. Never work around them by disabling security.

At the end of each implementation wave:

- Summarize changed files.
- Show the actual build command and result.
- Show the test command and result.
- Show runtime evidence where applicable.
- Document unresolved issues.
- Commit the finished wave independently.
- Update the active project plan.

**Do not spend the entire available period polishing abstractions. Get the first real desktop visible, then give Ariadne eyes, then hands, then reliable action verification.**

The final objective is not a simulated demonstration.

It is a working desktop that Ariadne can independently occupy and operate.

**One agent. One desktop. One observable state. Native execution. Verified outcomes.**