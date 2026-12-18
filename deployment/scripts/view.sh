#!/bin/sh
# view.sh — open the read-only human viewer on the ariadne-desktop pod.
#
# VNC auth is mandatory (wave 5): x11vnc runs with -rfbauth and resets any
# client that does not present the DES password. TigerVNC reads the same
# storepasswd-format file that create-pod.sh provisions into the runtime
# dir, so -PasswordFile is the whole secret handoff.
set -eu

RUN="${ARIADNE_DESKTOP_RUN:-$HOME/.local/share/ariadne-desktop/run}"
PASS="$RUN/vnc.passwd"
HOST="${ARIADNE_DESKTOP_VNC_HOST:-127.0.0.1}"
PORT="${ARIADNE_DESKTOP_VNC_PORT:-5900}"

[ -f "$PASS" ] || {
  echo "no vnc.passwd at $PASS — provision it first (create-pod.sh)" >&2
  exit 1
}

exec vncviewer -ViewOnly -PasswordFile "$PASS" "${HOST}:${PORT}"
