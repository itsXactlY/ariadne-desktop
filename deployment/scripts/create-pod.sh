#!/usr/bin/env bash
# Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

# Create the ariadne-desktop pod (PLAN.md §13.3, §14). Idempotent: removes any
# previous pod of this name first. Does NOT start the runtime container — that is
# start-pod.sh. Persistent state lives under ~/.local/share/ariadne-desktop.
set -euo pipefail

POD="ariadne-desktop"
PUBLISH="127.0.0.1:5900:5900"   # VNC: loopback-only, host TigerVNC viewer connects here
DATA_DIR="${HOME}/.local/share/ariadne-desktop"

echo ">> preparing persistent dirs under ${DATA_DIR}"
mkdir -p "${DATA_DIR}/home" "${DATA_DIR}/workspace" "${DATA_DIR}/run"
chmod 700 "${DATA_DIR}/run"

echo ">> (re)creating pod ${POD}"
podman pod rm --ignore "${POD}" >/dev/null 2>&1 || true
podman pod create \
  --name "${POD}" \
  --userns=keep-id \
  --publish "${PUBLISH}"

echo ">> pod created. Start the runtime with scripts/start-pod.sh"
podman pod ps --filter "name=${POD}"
