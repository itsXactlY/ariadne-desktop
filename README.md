<!-- Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial -->

# Ariadne's desk — Native Computer Use Runtime

- Note from aLca :: Not even an *proof of concept* yet, but the first working prototype of a native Linux desktop runtime for Ariadne we hacked together in an few hours while bored. The goal is to provide a fully isolated, reproducible, and secure desktop environment that can be used for human-computer interaction in a controlled manner. This is an early-stage preview, and the implementation is still in progress. Feedback and contributions are welcome.

And for all the Rolerplayers out there, this is a reminder that the desktop runtime is not intended to be a replacement for your existing desktop environment. It is designed to be used in conjunction with Ariadne's other components, and should be treated as a separate, isolated environment. Now feel free to copy and paste as uaual. 

Merry Christmas!

--------------------------------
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
- [x] Subsystem skeleton + build fragment.
- [x] P1: Podman desktop visible on host VNC viewer.

Branch `private/desktop` is the working branch; nothing here is pushed.