# ariadne-desktop — Native Computer Use Runtime

Ariadne's own isolated Linux desktop: Xvfb + i3 + x11vnc inside a rootless
Podman pod, driven by a native C++ `desktopd` daemon over a Unix-domain
socket. No browser automation, no xdotool, no shell wrappers — i3 IPC,
XTEST, MIT-SHM, POSIX process management.

**Contract:** [`PLAN.md`](PLAN.md) (imported from
`ariadne/LabPlans/desktop.md`, 2026-12-18).

## Relationship to the other repos

This repo is deliberately **cut off from `ariadne` and `limbo-engine`** for
now: standalone build, standalone tests, no dependency on either codebase.
The blueprint's ariadne-integration sections (ToolRegistry, ToolGate, ACP
classification, harness config, image-marker transport) are implemented as
a *deferred integration wave* — the subsystem boundary is the Unix socket
protocol defined in PLAN.md §9, which is all ariadne will ever need.

## Layout (target, per PLAN.md §4/§13/§15)

```text
src/desktop/     daemon + host-client library (types, protocol, i3 IPC,
                 capture, input, coordinator, verifier, ...)
src/tools/       desktop_tools.cpp (tool factory — integration wave)
src/desktopd/    desktopd_main.cpp (container PID 1)
tests/           standalone CHECK-style test binaries
deployment/      Containerfile, i3 config, applications.yaml, pod scripts
docs/            ARCHITECTURE / PROTOCOL / SECURITY / OPERATIONS / ...
mk/              desktop.mk build fragment
```

## Status

- [x] Repo bootstrap on branch `private/desktop` (local-only, no remote —
      private by construction).
- [x] P0 environment inventory — see `docs/ENVIRONMENT.md`.
- [ ] Subsystem skeleton + build fragment.
- [ ] P1: Podman desktop visible on host VNC viewer.

Branch `private/desktop` is the working branch; nothing here is pushed.