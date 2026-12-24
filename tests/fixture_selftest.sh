#!/usr/bin/env bash
# Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

# fixture_selftest.sh -- self-test for build_w1_5/fixture_xapp (counter mode).
#
# Starts a PRIVATE Xvfb on :97 (800x600x24), launches the fixture with a
# window-id-file, waits for the id, exercises it (XTEST click via xdotool if
# available, else mapped-check via xwininfo, else process-alive), then
# SIGTERMs it and asserts clean exit 0 with no orphan processes.
#
# HARD RULE: never touches display :0 (host desktop with i3). Only :97.
# Prints SKIP and exits 0 if Xvfb is missing.

set -u

cd "$(dirname "$0")/.." || { echo "FAIL: cannot cd to repo root"; exit 1; }

BIN="build_w1_5/fixture_xapp"
DISP=":97"
XVFB_SOCK="/tmp/.X11-unix/X97"
IDFILE="$(mktemp -u "${TMPDIR:-/tmp}/dd_fixture_winid.XXXXXX")"
XVFB_PID=""
FIX_PID=""

cleanup() {
    if [ -n "$FIX_PID" ] && kill -0 "$FIX_PID" 2>/dev/null; then
        kill -TERM "$FIX_PID" 2>/dev/null
        wait "$FIX_PID" 2>/dev/null
    fi
    if [ -n "$XVFB_PID" ] && kill -0 "$XVFB_PID" 2>/dev/null; then
        kill -TERM "$XVFB_PID" 2>/dev/null
        wait "$XVFB_PID" 2>/dev/null
    fi
    rm -f "$IDFILE"
}
trap cleanup EXIT

if ! command -v Xvfb >/dev/null 2>&1; then
    echo "SKIP: Xvfb not found"
    exit 0
fi

if [ ! -x "$BIN" ]; then
    echo "FAIL: $BIN not built -- build it first (see task build command)"
    exit 1
fi

# Refuse to run if :97 somehow already belongs to something (be paranoid).
if [ -S "$XVFB_SOCK" ]; then
    echo "SKIP: $XVFB_SOCK already exists; assuming another Xvfb owns :97"
    exit 0
fi

# --- start private Xvfb -----------------------------------------------------
Xvfb "$DISP" -screen 0 800x600x24 >/dev/null 2>&1 &
XVFB_PID=$!

ready=0
for _ in $(seq 1 50); do
    if [ -S "$XVFB_SOCK" ]; then
        if command -v xset >/dev/null 2>&1; then
            DISPLAY="$DISP" xset q >/dev/null 2>&1 && { ready=1; break; }
        else
            ready=1; break
        fi
    fi
    kill -0 "$XVFB_PID" 2>/dev/null || break
    sleep 0.1
done
if [ "$ready" -ne 1 ]; then
    echo "FAIL: private Xvfb $DISP did not come up"
    exit 1
fi
echo "ok: private Xvfb $DISP up (pid $XVFB_PID)"

# --- launch fixture in counter mode -----------------------------------------
"$BIN" --display "$DISP" --mode counter --window-id-file "$IDFILE" \
    >/dev/null 2>&1 &
FIX_PID=$!

wid=""
for _ in $(seq 1 100); do
    if [ -s "$IDFILE" ]; then
        wid="$(cat "$IDFILE" 2>/dev/null)"
        [ -n "$wid" ] && break
    fi
    kill -0 "$FIX_PID" 2>/dev/null || break
    sleep 0.1
done

if [ -z "$wid" ] || ! kill -0 "$FIX_PID" 2>/dev/null; then
    echo "FAIL: fixture did not write window-id file (wid='$wid')"
    exit 1
fi
echo "ok: window-id file written (window id $wid, pid $FIX_PID)"

# --- exercise: XTEST click / mapped check (best effort, per availability) ----
if command -v xdotool >/dev/null 2>&1; then
    if DISPLAY="$DISP" xdotool search --name "DD Fixture Counter" >/dev/null 2>&1; then
        echo "ok: xdotool found the 'DD Fixture Counter' window"
        if DISPLAY="$DISP" xdotool mousemove 200 200 click 1 >/dev/null 2>&1; then
            echo "ok: XTEST click sent via xdotool"
        else
            echo "WARN: xdotool click failed (XTEST extension?)"
        fi
    else
        echo "WARN: xdotool search found no 'DD Fixture Counter' window"
    fi
elif command -v xwininfo >/dev/null 2>&1; then
    if DISPLAY="$DISP" xwininfo -id "$wid" 2>/dev/null | grep -q "Map State: IsViewable"; then
        echo "ok: xwininfo reports window mapped"
    else
        echo "FAIL: xwininfo does not report window mapped"
        exit 1
    fi
else
    if kill -0 "$FIX_PID" 2>/dev/null; then
        echo "ok: no xdotool/xwininfo; process alive + id file written (best effort)"
    else
        echo "FAIL: fixture process died early"
        exit 1
    fi
fi

# --- SIGTERM -> clean exit 0, no orphans -------------------------------------
kill -TERM "$FIX_PID"
wait "$FIX_PID"
rc=$?
FIX_PID=""
if [ "$rc" -ne 0 ]; then
    echo "FAIL: fixture exited with status $rc after SIGTERM (expected 0)"
    exit 1
fi
echo "ok: fixture exited 0 after SIGTERM"

if pgrep -x fixture_xapp >/dev/null 2>&1; then
    echo "FAIL: leftover fixture_xapp process(es):"
    pgrep -ax fixture_xapp || true
    exit 1
fi
echo "ok: no leftover fixture_xapp processes"

echo "PASS: fixture_selftest"
exit 0