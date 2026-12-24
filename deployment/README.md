<!-- Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial -->

# ariadne-desktop — deployment

The Podman runtime for the headless i3 desktop (PLAN.md §13, §14). Everything
here is host-side; the image itself is built from the repo root context.

## Layout

| Path | What |
|---|---|
| `Containerfile` | multi-stage: `builder` compiles `desktopd`, `runtime` carries the X stack + the binary |
| `.containerignore` | keeps `.git`, docs, build output out of the context |
| `config/i3.config` | minimal valid i3 config (no bar, no autostart) |
| `applications/applications.yaml` | §8 app manifest; only `terminal` (urxvt) is enabled |
| `scripts/build-image.sh` | builds `localhost/ariadne-desktop:dev` + writes `.build-manifest` |
| `scripts/create-pod.sh` | (re)creates the `ariadne-desktop` pod, loopback VNC publish |
| `scripts/start-pod.sh` | runs `desktop-runtime` in the pod with the isolation envelope |
| `scripts/stop-pod.sh` | stops + removes the pod; **never** deletes user data |
| `scripts/inspect-pod.sh` | read-only pod/container/log/runtime-dir inspection |
| `scripts/smoke-test.sh` | the P1 acceptance gate; non-zero on any failure |
| `quadlet/*.container,*.pod` | systemd/quadlet form of the above (later phase, not yet wired) |

## Lifecycle

```sh
deployment/scripts/build-image.sh     # 1. build the image
deployment/scripts/create-pod.sh      # 2. create the pod
deployment/scripts/start-pod.sh       # 3. start the runtime
deployment/scripts/smoke-test.sh      # 4. verify the desktop is live
deployment/scripts/inspect-pod.sh     #    look around
deployment/scripts/stop-pod.sh        # 5. tear down (data preserved)
```

## Viewing the desktop

The pod publishes VNC on **loopback only**: `127.0.0.1:5900`. The operator has
TigerVNC 1.16.2, so:

```sh
vncviewer 127.0.0.1:5900
```

## Persistent paths

Host `~/.local/share/ariadne-desktop/` is bind-mounted in:

| Host | Container | Purpose |
|---|---|---|
| `home/` | `/home/ariadne` | app state |
| `workspace/` | `/workspace` | working files |
| `run/` | `/run/ariadne` | control socket, Xauthority cookie, i3 IPC |

`run/` is `chmod 700`. These survive container/pod restart and are the only
state that does.

## Isolation envelope

`--userns=keep-id --cap-drop=ALL --security-opt=no-new-privileges
--pids-limit=512 --memory=4g --cpus=3 --shm-size=256m --tmpfs=/tmp:rw,nosuid,noexec`.
The VNC port is published on loopback only — never `0.0.0.0`.

## Deliberate deviations from PLAN.md

1. **`/run` is not tmpfs-ized.** PLAN.md §13.3 lists a private `/run`; here the
   control socket + cookie + i3 IPC live under `/run/ariadne`, which is a bind
   mount so they persist across restart. The bind mount takes precedence.
2. **x11vnc auth deferred.** The runtime starts `x11vnc -viewonly` without a
   password file until `desktopd` generates `vnc.passwd` in the runtime dir;
   the loopback-only publish is the interim guard.
3. **Smoke-test Xauthority path.** `smoke-test.sh` assumes the cookie is at
   `/run/ariadne/Xauthority`; if `desktopd` uses a different filename, update
   the script (it is the single source of that assumption).

## Build manifest

`scripts/build-image.sh` writes `.build-manifest` with the build date, git
commit, podman version, image digest, and base image — the audit trail the P0
inventory asked for.
