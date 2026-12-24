#!/usr/bin/env bash
# Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

# Stop the ariadne-desktop runtime and remove the pod (PLAN.md §14).
# Persistent user data under ~/.local/share/ariadne-desktop is NEVER deleted on
# ordinary shutdown — that is the whole point of the bind mounts.
set -euo pipefail

POD="ariadne-desktop"
NAME="desktop-runtime"

echo ">> stopping ${NAME}"
podman stop "${NAME}" >/dev/null 2>&1 || true

echo ">> removing pod ${POD}"
podman pod rm "${POD}" >/dev/null 2>&1 || true

echo ">> stopped. Persistent data preserved under ~/.local/share/ariadne-desktop"
