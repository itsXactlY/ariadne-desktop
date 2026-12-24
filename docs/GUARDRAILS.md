<!-- Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial -->

# GUARDRAILS — invariants that survive every future turn

## G1. The host i3 is NEVER touched. Ever.

The operator's host desktop **is i3** (Garuda/Arch, X11). No agent, script,
daemon, or test may ever kill, signal, restart, or otherwise disturb host
processes: `i3`, `Xorg`, `x11vnc`, `Xvfb`, or any display-stack binary running
on the host.

**The sandbox is the boundary.** This project's entire display stack — Xvfb,
i3, x11vnc, xterm — runs *inside* the rootless podman pod
(`ariadne-desktop`). The host only ever sees:

- the pod's containers (managed via `podman` CLI only), and
- a bind-mounted runtime directory under `~/.local/share/ariadne-desktop`.

### Rules that follow

1. **No name-based kills.** No `pkill`/`killall` anywhere in this repo. Kill
   only by explicit PID of a process the repo itself spawned (`::kill(pid, …)`
   in `src/desktop/session.cpp` is the one sanctioned pattern, and it runs
   inside the container's PID namespace regardless).
2. **Stop = podman.** `stop-pod.sh` and friends may only use
   `podman pod stop/rm` and `podman container stop/rm`. Nothing else.
3. **Host display state is read-only to us.** The host i3 config, socket, and
   processes are never read-modify-written by project code.
4. **Pre-commit audit.** Before any commit touching scripts:
   `grep -rnE 'pkill|killall' deployment/ src/ tests/ Makefile` must return
   empty.
5. **Verification without a viewer.** The host has no VNC viewer yet; verify
   headlessly (smoke-test.sh: i3-msg get_tree, /dev/tcp probe,
   desktopd screenshots). Never "fix" a display problem by restarting host
   display components.

### Why it matters

The host i3 is the operator's working desktop — killing it loses window state
and interrupts live work. The failure is annoying, not catastrophic, but it is
*always* a bug in this project: the container boundary exists precisely so
this can never happen. If a stop script is ever seen to reach the host, the
script is wrong, not the environment.