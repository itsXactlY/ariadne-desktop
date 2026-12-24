#!/usr/bin/env bash
# Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

# Build the ariadne-desktop runtime image and record a build manifest.
# PLAN.md §13.3 / §14. Run from anywhere; resolves its own repo root.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
IMAGE="localhost/ariadne-desktop:dev"
MANIFEST="${SCRIPT_DIR}/../.build-manifest"

cd "${REPO_ROOT}"

echo ">> building ${IMAGE} from ${REPO_ROOT}/deployment/Containerfile"
# .containerignore keeps the context lean; the Containerfile's builder stage
# compiles desktopd from the copied source tree.
podman build \
  --ignorefile "${REPO_ROOT}/deployment/.containerignore" \
  -f "${REPO_ROOT}/deployment/Containerfile" \
  -t "${IMAGE}" \
  "${REPO_ROOT}"

echo ">> recording build manifest"
# Provenance from the builder stage (PLAN.md §15): compiler + flags + binary
# hash, extracted from build-info.txt that the Containerfile's builder writes.
podman build \
  --ignorefile "${REPO_ROOT}/deployment/.containerignore" \
  -f "${REPO_ROOT}/deployment/Containerfile" \
  --target builder \
  -t "${IMAGE}-builder" \
  "${REPO_ROOT}" > /dev/null
BUILDER_INFO="$(podman run --rm --entrypoint /bin/cat "${IMAGE}-builder" /src/build-info.txt 2>/dev/null || true)"
COMPILER_LINE="$(printf '%s\n' "${BUILDER_INFO}" | sed -n 's/^compiler=//p' | head -1)"
FLAGS_LINE="$(printf '%s\n' "${BUILDER_INFO}" | sed -n 's/^build_flags=//p' | head -1)"
BINARY_SHA="$(printf '%s\n' "${BUILDER_INFO}" | awk '/^[0-9a-f]{64} /{print $1; exit}')"
podman rmi -q "${IMAGE}-builder" > /dev/null 2>&1 || true
{
  echo "# ariadne-desktop build manifest (written by scripts/build-image.sh)"
  echo "build_date=$(date -u +%Y-%m-%dT%H:%M:%SZ)"
  echo "git_commit=$(git -C "${REPO_ROOT}" rev-parse HEAD 2>/dev/null || echo unknown)"
  echo "podman_version=$(podman --version)"
  echo "image_ref=${IMAGE}"
  echo "image_digest=$(podman image inspect "${IMAGE}" --format '{{.Digest}}' 2>/dev/null || echo unknown)"
  echo "base_image=$(podman image inspect "${IMAGE}" --format '{{.FromImage}}' 2>/dev/null || echo unknown)"
  echo "compiler_version=${COMPILER_LINE:-unknown}"
  echo "build_flags=${FLAGS_LINE:-unknown}"
  echo "runtime_binary_sha256=${BINARY_SHA:-unknown}"
  echo "## runtime package versions (dpkg-query, runtime stage):"
  podman run --rm --entrypoint /usr/bin/dpkg-query "${IMAGE}" \
    -W -f '${Package}=${Version} ' 2>/dev/null | tr ' ' '\n' || echo "(unavailable)"
} > "${MANIFEST}"

echo ">> manifest:"
cat "${MANIFEST}"
echo ">> done: ${IMAGE}"
