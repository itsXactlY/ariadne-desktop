<!-- Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial -->

# P0 Environment Inventory — 2026-12-18

Measured on the host (Garuda/Arch, kernel 7.3.7-zen1-1-zen), not assumed.

## Container runtime — READY

| Check | Result |
|---|---|
| podman | 6.2.1, `rootless: true` |
| cgroups | v2 |
| networking | pasta (rootlessNetworkCmd), rootlessport forwarder |
| storage | overlay, runRoot `/run/user/1000/containers` |
| subuid/subgid | `alca:100000:65536` — UID mapping available |
| user namespaces | `max_user_namespaces = 127673` |
| functional test | `podman run --rm docker.io/library/hello-world` pulled + ran, exit 0 |
| registry access | docker.io pull works |

No blockers. Local registry `127.0.0.1:5007` also exists (mazemaker images) —
irrelevant here, but note podman can reach it.

## Display stack

| Binary | Host | Needed where |
|---|---|---|
| Xvfb | present (`/usr/bin/Xvfb`) | container (host copy irrelevant) |
| i3 | present | container |
| x11vnc | **absent** | container only — install inside image |
| Xorg | present | n/a |

## Host-side VNC viewer — RESOLVED 2026-12-18

`vncviewer --version` now reports **TigerVNC Version 1.16.2** (built
2026-11-10). PLAN.md §13.4's native viewer window is satisfiable:
`vncviewer 127.0.0.1:5900` once the pod is up. The P0 gap is closed.

Also absent on host: `xterm` — irrelevant, apps run inside the image.

## Disk

`/home` and `/` on the same volume: 79 GiB free of 432 GiB (82% used).
Enough for a Debian-slim multi-stage image plus base image, but the image
build must stay lean and the build cache monitored.

## Verdict

P0 exit criteria fully met — every host-side dependency for P1/P2 is now
present (rootless podman, docker.io pull, host VNC viewer). Proceed:
subsystem skeleton, Containerfile, first visible desktop.