#!/usr/bin/env bash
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

# 3. i3 answers its IPC socket with a live window tree.
#    Assumption: desktopd writes the Xauthority cookie to <runtime_dir>/Xauthority
#    and i3's IPC socket is pinned at /run/ariadne/i3.sock (I3SOCK env — the
#    name i3 actually reads; I3SOCKET is silently ignored by i3 >= 4.22).
i3_tree() {
  podman exec \
    -e DISPLAY=:0 \
    -e XAUTHORITY=/run/ariadne/Xauthority \
    "${NAME}" i3-msg -t get_tree
}
check "i3-msg get_tree responds" bash -c "i3_tree | grep -q 'nodes'"

# 4. VNC endpoint reachable from the host loopback.
check "VNC port ${VNC_PORT} open on host" \
  bash -c "timeout 3 bash -c 'exec 3<>/dev/tcp/${VNC_HOST}/${VNC_PORT}'"

echo
echo "== summary: ${pass} passed, ${fail} failed =="
if [ "${fail}" -ne 0 ]; then
  echo "SMOKE TEST FAILED"
  exit 1
fi
echo "SMOKE TEST PASSED — desktop is live. View with: vncviewer ${VNC_HOST}:${VNC_PORT}"
