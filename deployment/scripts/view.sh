#!/bin/sh
# Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

# view.sh — open the read-only human viewer on the ariadne-desktop pod.
#
# VNC auth is mandatory (wave 5): x11vnc runs with -rfbauth and resets any
# client that does not present the DES password. TigerVNC reads the same
# storepasswd-format file that create-pod.sh provisions into the runtime
# dir, so -PasswordFile is the whole secret handoff.
#
# Resolution-adaptive (castle tuning): probes the RFB ServerInit for the
# real framebuffer size, fits it to the local screen (largest rect with the
# framebuffer's aspect at 90% of screen area, never upscaled), and passes
# the result as viewer geometry. The probe is best-effort: x11vnc serves
# one client at a time, so when another viewer is already connected the
# ServerInit never arrives and the script falls back to a plain
# native-size connection. RemoteResize stays off — Xvfb cannot resize
# anyway.
set -eu

RUN="${ARIADNE_DESKTOP_RUN:-$HOME/.local/share/ariadne-desktop/run}"
PASS="$RUN/vnc.passwd"
HOST="${ARIADNE_DESKTOP_VNC_HOST:-127.0.0.1}"
PORT="${ARIADNE_DESKTOP_VNC_PORT:-5900}"

[ -f "$PASS" ] || {
  echo "no vnc.passwd at $PASS — provision it first (create-pod.sh)" >&2
  exit 1
}

# --- probe the RFB framebuffer -------------------------------------------------
# ServerInit: 24 bytes, first 4 = framebuffer width/height (big-endian u16).
# Sent only after the client's version reply — and only when x11vnc is not
# already serving a client. Short timeout; any failure = no geometry.
FB=""
if command -v python3 >/dev/null 2>&1; then
  FB=$(python3 - "$HOST" "$PORT" <<'PY' 2>/dev/null || true
import socket, struct, sys
try:
    s = socket.create_connection((sys.argv[1], int(sys.argv[2])), timeout=3)
    s.settimeout(3)
    banner = s.recv(12)
    if banner.startswith(b"RFB "):
        s.sendall(b"RFB 003.008\n")
        hdr = b""
        while len(hdr) < 24:
            c = s.recv(24 - len(hdr))
            if not c:
                break
            hdr += c
        if len(hdr) >= 4:
            print("%dx%d" % struct.unpack(">HH", hdr[:4]))
    s.close()
except Exception:
    pass
PY
)
fi

# --- local screen ----------------------------------------------------------------
LOC=""
if command -v xdpyinfo >/dev/null 2>&1 && [ -n "${DISPLAY:-}" ]; then
  LOC=$(xdpyinfo 2>/dev/null | awk '/dimensions:/{print $2}') || LOC=""
fi

# --- fit: largest rect with the framebuffer's aspect at 90% of the screen ------
# Integer-only; never upscales past the framebuffer. Empty = no geometry.
GEOM=""
if [ -n "$FB" ] && [ -n "$LOC" ]; then
  fbw=${FB%x*}; fbh=${FB#*x}
  lw=${LOC%x*}; lh=${LOC#*x}
  case "$fbw$fbh$lw$lh" in
    *[!0-9]*) ;;  # non-numeric: skip geometry
    *)
      bw=$((lw * 9 / 10)); bh=$((lh * 9 / 10))
      if [ "$fbw" -gt 0 ] && [ "$fbh" -gt 0 ] && [ "$bw" -gt 0 ] && [ "$bh" -gt 0 ]; then
        # compare fbw*bh vs fbh*bw to pick the limiting dimension
        if [ $((fbw * bh)) -le $((fbh * bw)) ]; then
          w=$bw; h=$((fbh * bw / fbw))
        else
          h=$bh; w=$((fbw * bh / fbh))
        fi
        [ "$w" -gt "$fbw" ] && w=$fbw
        [ "$h" -gt "$fbh" ] && h=$fbh
        x=$(( (lw - w) / 2 )); y=$(( (lh - h) / 2 ))
        GEOM="-geometry ${w}x${h}+${x}+${y}"
      fi
      ;;
  esac
fi

if [ -n "$GEOM" ]; then
  # GEOM is either empty or exactly "-geometry WxH+X+Y" (two vetted tokens).
  # shellcheck disable=SC2086
  set -- $GEOM
  exec vncviewer -ViewOnly -PasswordFile "$PASS" "$@" "$HOST:$PORT"
else
  exec vncviewer -ViewOnly -PasswordFile "$PASS" "$HOST:$PORT"
fi