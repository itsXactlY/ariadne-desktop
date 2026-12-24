#!/bin/sh
# Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

# desktop-start.sh — the castle's self-introduction, executed by i3 once at
# startup (see deployment/config/i3.config, `exec --no-startup-id`).
#
# Deterministic contract (PLAN.md §13.2 extended for wave 8):
#   1. Exactly one terminal opens, TILED like every other window (no floating,
#      no centering — i3 tiles it), titled "ariadne@castle" — the same window
#      the desktop_launch IPC verb would open (same binary, same argv).
#   2. A one-shot fastfetch with the Hermelin castle skin prints in it,
#      followed by a plain shell prompt. No loops, no daemons.
#   3. The terminal binary is urxvt, full stop. There is no xterm fallback:
#      a missing urxvt is a loud, visible failure, not a silent downgrade.
#
# Observation note: this is the "look at me work" entry point — the user's
# VNC viewer shows exactly this session from the inside (DoD §20).

TERM_BIN=urxvt
# Keep argv identical to deployment/applications/applications.yaml:terminal.
TERM_ARGS='-fa DejaVu Sans Mono -fs 13 -bg #14141c -fg #b8b8cc -xrm URxvt*cursorColor:#f5b731 -title ariadne@castle'
FETCH_CMD='fastfetch --config /var/lib/ariadne/fastfetch/skin.jsonc'

if ! command -v "$TERM_BIN" >/dev/null 2>&1; then
    echo "desktop-start.sh: FATAL: $TERM_BIN not in image — refusing to fall back" >&2
    exit 1
fi
# shellcheck disable=SC2086
exec "$TERM_BIN" $TERM_ARGS -e /bin/sh -c "$FETCH_CMD; exec /bin/sh -i"