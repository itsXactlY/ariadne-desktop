<!-- Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial -->

# DOODAD — what this thing is, and where it can go

## What it is

A **desktop for agents**, not for humans. `ariadne-desktop` is a rootless
podman pod running a complete i3/X11 desktop (Xvfb + i3 + x11vnc) that an
agent harness drives programmatically over a framed Unix-socket protocol —
screenshots, window management, clipboard, synthetic input, app launching —
while a human watches read-only over loopback VNC.

The design point: **the agent gets a real desktop, and the host gets a
sandbox.** Everything an agent can break lives inside a container with a
read-only rootfs, no capabilities, resource bounds, and persistent state
 confined to three bind-mounted directories. The host's own i3 session is
structurally untouchable — there is no code path from agent to host display.

## What it enables (today)

1. **Visual agent loops**: capture → reason → act. Screenshot the pod's
   screen, decide, move/focus windows, type. The desktop is the agent's
   observation+action space.
2. **Verified automation**: every tool call passes schema validation, a
   verifier precondition/postcondition pair, and a coded-error contract —
   automation that fails loudly instead of corrupting state.
3. **Human oversight without interference**: VNC is view-only and
   authenticated; a human can watch what the agent does and never has to
   police it.
4. **Persistent agent workspace**: `/workspace` and the agent's home survive
   pod restarts; the desktop is a place, not a session.
5. **A second computer for the swarm**: this pod is one instance of the
   pattern — any agent can be given "a desktop" the same way it is given a
   terminal or a browser.

## What it is NOT (yet)

- Not Wayland, not GPU-accelerated, not audio. Xvfb is software-rendered;
  i3 is X11-only. That is deliberate: X11's IPC and selection model are the
  reason the control plane is simple.
- Not multi-user. One supervisor, one session, one agent at a time.

## Evolution potential (hypotheses, each needs a benchmark before it becomes a feature)

| Direction | Why it's plausible | What must be measured |
|---|---|---|
| **Multi-session pods** (N independent desktops, one pod template) | the supervisor is already per-session; state dirs are per-pod | pod density vs. 4g/3cpu envelope; i3 per-session memory |
| **Wayland + cage/sway headless** | kills X11 selection hacks; native screencopy | tool-protocol churn; i3→sway IPC parity |
| **GPU passthrough / virgl** | vision agents want real rendering | `/dev/dri` leak risk vs. rootfs invariants; perf gain on capture-heavy loads |
| **Audio tap** (pulse/pipewire socket into pod) | agent-produced media needs ears-out | latency + isolation (pulse socket is a capability leak?) |
| **Encrypted remote viewer path** (Tailscale/WireGuard in front of 5900) | humans away from the box | key management; keeps loopback-only invariant intact |
| **Snapshot/restore of `/run` + `/workspace`** | agent state as a checkpointable unit | restore determinism; i3 state reconstruction |

The invariant that must survive every direction: **GUARDRAILS G1 — the host
desktop is never touched. The pod is the boundary.**