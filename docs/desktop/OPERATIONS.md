<!-- Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial -->

# OPERATIONS — ariadne-desktop

Everything needed to build, run, verify, and recover the desktop pod.
Host side effects: none beyond podman + one loopback port. Guardrails:
`docs/GUARDRAILS.md` — read first, obey always.

## 1. Build & test (host)

```sh
cd ~/projects/ariadne-desktop
make BUILD=build            # builds desktopd + all test binaries (-Werror)
make BUILD=build test       # 14 test binaries; all must PASS
```

## 2. Image build & pod lifecycle

```sh
deployment/scripts/build-image.sh    # → localhost/ariadne-desktop:dev
deployment/scripts/create-pod.sh     # (re)creates pod ariadne-desktop; idempotent
deployment/scripts/start-pod.sh      # starts desktop-runtime in the pod
deployment/scripts/smoke-test.sh     # acceptance gate; exits nonzero on FAIL
deployment/scripts/inspect-pod.sh    # state dump
deployment/scripts/stop-pod.sh       # stops runtime + removes pod (data kept)
```

Pod: `ariadne-desktop` (userns=keep-id). Runtime container: `desktop-runtime`
(read-only rootfs, cap-drop ALL, pids 512, 4g/3cpu, shm 256m).
VNC endpoint: `127.0.0.1:5900` (loopback only).
Persistent data: `~/.local/share/ariadne-desktop/{home,workspace,run}` —
never deleted on ordinary shutdown.

## 3. VNC auth provisioning (required since wave 5, §17.10)

desktopd refuses to start x11vnc unless a password file exists. Provision:

```sh
x11vnc -storepasswd '<password>' ~/.local/share/ariadne-desktop/run/vnc.passwd
chmod 600 ~/.local/share/ariadne-desktop/run/vnc.passwd
deployment/scripts/stop-pod.sh && deployment/scripts/create-pod.sh \
  && deployment/scripts/start-pod.sh
```

Without the file the desktop still runs fully headless (socket + i3 functional);
the log line says exactly this.

## 4. Human viewer

```sh
deployment/scripts/view.sh   # one-shot: resolves the password file, launches the viewer
# or directly:
vncviewer -ViewOnly -PasswordFile ~/.local/share/ariadne-desktop/run/vnc.passwd 127.0.0.1:5900
```

Auth is mandatory since wave 5. A viewer that connects without the
password (or with the wrong one) is reset by x11vnc at the DES handshake;
TigerVNC then shows "read: Die Verbindung wurde vom Kommunikationspartner
zurückgesetzt (104)" and offers to reconnect. That dialog is an auth
rejection, not a dead server: check `vnc.passwd` exists in the runtime dir
and pass it with `-PasswordFile`.

Viewer is view-only; humans observe, agents drive via the control socket.

**Pitfall — "104" that is NOT auth.** The same reset dialog can appear when
`vnc.passwd` is correct but the pod's pasta forward is stale (e.g. after a
container restart re-created the netns). passt still accepts the host socket,
so a bare TCP connect "passes", but nothing reaches x11vnc. Fix with a full
recreate (§6). Verify the real path with the RFB banner probe, not a TCP open:
`exec 3<>/dev/tcp/127.0.0.1/5900; read -r -t 4 b <&3; [ "$b" = "RFB 003.008" ] && echo OK`.

## 5. Agent control plane

Socket: `~/.local/share/ariadne-desktop/run/desktop.sock` (0600, unix-only).
Speak §10 (4-byte LE length + opcode) via `src/desktop/client` (built as
`build/desktop-client`); tools are defined in `src/desktop/tool_schema.cpp`
and dispatched through DesktopCore.

## 6. Recovery / troubleshooting

| Symptom | Move |
|---|---|
| smoke-test FAIL | `podman logs desktop-runtime` — desktopd logs every spawn/exit |
| VNC port closed | check `vnc.passwd` exists (§3); check `pgrep -x x11vnc` inside container |
| VNC "104" dialog but `vnc.passwd` is correct | pod's pasta forward is **stale** (container restart re-created the netns). passt accepts the host socket so a TCP connect "passes", but nothing reaches x11vnc. Full recreate (§6 last row). Verify with the RFB banner probe, not a TCP open. |
| i3 dead, desktopd alive | supervisor restarts i3 automatically; if loop persists, `stop-pod.sh` + full recreate |
| Xvfb dead | whole stack restarts via supervisor (`handleCrash`); check shm (256m) |
| socket missing on host | container down: `podman ps --filter pod=ariadne-desktop` |
| anything weird | `stop-pod.sh && create-pod.sh && start-pod.sh` — persistent data survives |

Never reach for `pkill`/`killall`/host-side display tools — GUARDRAILS G1.
Stop = `podman` only.

## 7. Definition of Done — evidence

Each wave's DoD is: tests green, image rebuilt, pod redeployed, smoke gate
all-PASS, viewer connects, persistence verified across restart, bounds
verified. Latest evidence is appended below by the operating turn.

### Evidence log

- 2026-12-18 wave 4 (integration): 11/11 test binaries PASS under `-Werror`
  (commit `750474a`).
- 2026-12-18 wave 5 (security): 14/14 PASS incl. `desktop_session` VNC-auth
  path; read-only rootfs + mandatory `vnc.passwd` (commit `3bd0671`).
- 2026-12-18 wave 6 (docs + skills + live verification): image rebuilt with
  wave-5 hardening, pod recreated. Evidence, all measured live:
  - smoke gate 6/6 PASS after rebuild, and 6/6 PASS again after
    `podman restart desktop-runtime` (stack self-heals).
  - viewer: TigerVNC 1.16.2 connected + authenticated against
    127.0.0.1:5900, stayed up 8 s (timeout kill, exit 124).
  - negative auth test: wrong password → connection reset at handshake on
    every retry, 0 rects / 0 pixels served (no framebuffer before auth).
  - persistence: marker file in /workspace survived container restart.
  - bounds: ReadonlyRootfs=true; CAP_CHOWN/DAC_OVERRIDE/FOWNER/FSETID/KILL/
    NET_BIND_SERVICE/SETFCAP/SETGID/SETPCAP/SETUID/SYS_CHROOT dropped;
    no-new-privileges; memory 4 GiB, memsw 8 GiB; pids-limit 512;
    shm 62.5 MiB; binds limited to home/, workspace/, run/.
 - in-container user uid=1000(ariadne) under keep-id userns
   (0→1000); plaintext password files deleted after the test.
- 2026-12-18 VNC reachability fix: removed `-localhost` from the x11vnc argv
  in `src/desktop/session.cpp`. Under podman pasta, `-p 127.0.0.1:5900:5900`
  forwards to the container's routable address (169.254.1.2), so a service
  bound to 127.0.0.1 *inside* the container was unreachable through the
  forward → host viewer got the "104" reset dialog. The §17.10 loopback
  guarantee is enforced by the publish spec + container isolation, not by
  x11vnc's bind address. Also hardened `smoke-test.sh` check #4 from a bare
  TCP open to an RFB banner read (`RFB 003.008`) — a TCP open alone is a
  false positive when passt's forward is stale. Verified live: x11vnc cmdline
  has no `-localhost`, RFB banner reads OK, TigerVNC viewer connected + held
  (exit 124), smoke 6/6 PASS.