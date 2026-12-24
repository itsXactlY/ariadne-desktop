#!/usr/bin/env bash
# Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

# Start the ariadne-desktop runtime container inside the pod (PLAN.md §13.3, §14).
#
# Isolation envelope (PLAN.md §13.3):
#   userns=keep-id          inherited from the POD (create-pod.sh sets it at pod
#                           level): host uid 1000 maps through, bind mounts are
#                           owned correctly. Per-container --userns is rejected
#                           by podman when joining a pod with an infra container.
#   --cap-drop=ALL          no capabilities beyond what the user already has
#   --security-opt          no new privileges
#   --pids-limit 512        fork-bomb containment
#   --memory 4g --cpus 3    resource envelope
#   --shm-size 256m         X server shared memory
#   --tmpfs /tmp            ephemeral, non-executable scratch
#
# Deliberate deviation from PLAN.md: /run is NOT tmpfs-ized, because the control
# socket / Xauthority cookie / i3 IPC live under /run/ariadne, which is a bind
# mount (persistent across restart). The mount wins; see deployment/README.md.
set -euo pipefail

POD="ariadne-desktop"
NAME="desktop-runtime"
IMAGE="localhost/ariadne-desktop:dev"
DATA_DIR="${HOME}/.local/share/ariadne-desktop"

echo ">> starting ${NAME} in pod ${POD}"
podman run -d \
  --pod "${POD}" \
  --name "${NAME}" \
  --cap-drop=ALL \
  --security-opt=no-new-privileges \
  --pids-limit=512 \
  --memory=4g \
  --cpus=3 \
  --shm-size=256m \
  --tmpfs=/tmp:rw,nosuid,noexec \
  --tmpfs=/var/tmp:rw,nosuid,size=64m \
  --read-only \
  -v "${DATA_DIR}/home:/home/ariadne" \
  -v "${DATA_DIR}/workspace:/workspace" \
  -v "${DATA_DIR}/run:/run/ariadne" \
  -e DESKTOPD_SOCKET=/run/ariadne/desktop.sock \
  -e DESKTOPD_RUNTIME_DIR=/run/ariadne \
  -e "DESKTOPD_SCREEN=${ARIADNE_DESKTOP_SCREEN:-1600x1000x24}" \
  "${IMAGE}"

echo ">> waiting 2s for startup"
sleep 2
# NOTE: `podman ps --pod <name>` is invalid in podman 6.x ("takes no
# arguments"); filtering by pod goes through --filter.
podman ps --filter "pod=${POD}" --format 'table {{.Names}}\t{{.Status}}'
