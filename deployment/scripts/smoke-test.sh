#!/usr/bin/env bash
# Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

# P1 acceptance gate (PLAN.md §13.4). Exits non-zero on any failed check.
# Run after start-pod.sh. Each check prints PASS/FAIL; a summary line at the end.
set -uo pipefail

POD="ariadne-desktop"
NAME="desktop-runtime"
DATA_DIR="${HOME}/.local/share/ariadne-desktop"
VNC_HOST="127.0.0.1"
VNC_PORT="5900"

pass=0
fail=0
check() { # $1 label, $2.. command
  local label="$1"; shift
  if "$@" >/dev/null 2>&1; then
    echo "PASS  ${label}"
    pass=$((pass+1))
  else
    echo "FAIL  ${label}"
    fail=$((fail+1))
  fi
}

echo "== ariadne-desktop smoke test =="

# 1. Control socket exists on the host bind mount.
check "control socket ${DATA_DIR}/run/desktop.sock present" test -S "${DATA_DIR}/run/desktop.sock"

# 2. The three stack processes are alive inside the container.
check "Xvfb running"   podman exec "${NAME}" pgrep -x Xvfb
check "i3 running"     podman exec "${NAME}" pgrep -x i3
check "x11vnc running" podman exec "${NAME}" pgrep -x x11vnc

# 3. i3 answers its IPC socket with a live window tree. i3-msg discovers the
#    IPC socket via the I3_SOCKET_PATH root-window property, so DISPLAY +
#    XAUTHORITY (the cookie desktopd writes to <runtime_dir>/Xauthority) is
#    all it needs. Inlined: bash -c below runs a fresh shell that would not
#    see a shell function.
check "i3-msg get_tree responds" \
  bash -c "podman exec -e DISPLAY=:0 -e XAUTHORITY=/run/ariadne/Xauthority \
           ${NAME} i3-msg -t get_tree | grep -q '\"nodes\"'"

# 4. VNC endpoint reachable from the host loopback AND actually speaking RFB.
#    A bare TCP connect only proves the pod's passt forward accepted the
#    socket; passt can do that even when its forward to the container is
#    stale (e.g. after a container restart that re-created the netns). The
#    RFB banner read is the real liveness probe: x11vnc emits "RFB 003.008"
#    the instant a client connects, so a missing/reset banner means the
#    forward path is broken, not merely "the port is open".
check "VNC speaks RFB on host ${VNC_HOST}:${VNC_PORT}" \
  bash -c "timeout 4 bash -c 'exec 3<>/dev/tcp/${VNC_HOST}/${VNC_PORT}; read -r -t 4 banner <&3; [ \"\$banner\" = \"RFB 003.008\" ]'"

echo
echo "== summary: ${pass} passed, ${fail} failed =="
if [ "${fail}" -ne 0 ]; then
  echo "SMOKE TEST FAILED"
  exit 1
fi
echo "SMOKE TEST PASSED — desktop is live. View with: deployment/scripts/view.sh"
echo "(auth is mandatory: vncviewer -ViewOnly -PasswordFile ~/.local/share/ariadne-desktop/run/vnc.passwd ${VNC_HOST}:${VNC_PORT})"
