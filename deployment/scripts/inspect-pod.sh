#!/usr/bin/env bash
# Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

# Inspect the ariadne-desktop pod + runtime (PLAN.md §14). Read-only.
set -uo pipefail

POD="ariadne-desktop"
NAME="desktop-runtime"
DATA_DIR="${HOME}/.local/share/ariadne-desktop"

echo "== pod =="
podman pod ps --filter "name=${POD}" || true

echo
echo "== containers in pod =="
# NOTE: podman 6.x: `ps --pod <name>` is invalid; use --filter pod=.
podman ps -a --filter "pod=${POD}" --format 'table {{.Names}}\t{{.Status}}\t{{.Image}}' || true

echo
echo "== last 30 log lines (${NAME}) =="
podman logs --tail 30 "${NAME}" 2>&1 || true

echo
echo "== runtime dir on host (${DATA_DIR}/run) =="
ls -la "${DATA_DIR}/run" 2>&1 || true
