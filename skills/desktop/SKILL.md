<!-- Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial -->

---
name: desktop
description: Operate the ariadne-desktop podman pod (containerized i3/X11 desktop for agents). Use when starting/stopping/debugging the desktop pod, provisioning VNC auth, running smoke tests, or touching anything display-related. NEVER touch the host i3.
---

# desktop — ariadne-desktop pod operations

Repo: `~/projects/ariadne-desktop`. Docs: `docs/desktop/ARCHITECTURE.md`,
`docs/desktop/OPERATIONS.md`, guardrails in `docs/GUARDRAILS.md`.

## Absolute rules

1. **The host i3/Xorg/x11vnc/Xvfb are NEVER touched.** No `pkill`, no
   `killall`, no host-side display commands — ever. The pod is the boundary.
2. Stop/restart = `podman` only.
3. Persistent data lives in `~/.local/share/ariadne-desktop/` and is never
   deleted on ordinary shutdown.

## Core commands

```sh
cd ~/projects/ariadne-desktop
make BUILD=build test                     # 14 test binaries, all must pass
deployment/scripts/build-image.sh         # rebuild localhost/ariadne-desktop:dev
deployment/scripts/create-pod.sh          # recreate pod (idempotent)
deployment/scripts/start-pod.sh           # start desktop-runtime in pod
deployment/scripts/smoke-test.sh          # acceptance gate (must be all-PASS)
deployment/scripts/stop-pod.sh            # stop + remove pod (data kept)
podman logs desktop-runtime               # desktopd's own log = first debugging stop
```

## VNC auth (required)

x11vnc only starts if `~/.local/share/ariadne-desktop/run/vnc.passwd` exists:

```sh
x11vnc -storepasswd '<pass>' ~/.local/share/ariadne-desktop/run/vnc.passwd
chmod 600 ~/.local/share/ariadne-desktop/run/vnc.passwd
# then stop-pod.sh && create-pod.sh && start-pod.sh
```

Viewer: `vncviewer -ViewOnly -PasswordFile <that file> 127.0.0.1:5900`.

## Debug playbook

- Socket gone on host → container down → `podman ps --filter pod=ariadne-desktop`.
- VNC closed → missing vnc.passwd or x11vnc crashed → check logs + `pgrep -x x11vnc`
  via `podman exec desktop-runtime`.
- i3/Xvfb crash → supervisor restarts automatically; persistent loop → full
  recreate (stop → create → start). Persistent data survives.
- Integration behavior → `tests/integration_test.cpp` runs the real pod e2e.

## Architecture in one paragraph

desktopd (container PID 1) supervises Xvfb :80 → i3 → x11vnc (loopback,
view-only, authenticated) → catalog apps. Agents talk to desktopd over
`/run/ariadne/desktop.sock` (unix, 0600, §10 framed protocol: 4-byte LE
length + opcode). Humans watch via VNC; they never drive. Container is
read-only rootfs, cap-drop ALL, 512 pids, 4g/3cpu. Module map and call path:
`docs/desktop/ARCHITECTURE.md` §2–3.