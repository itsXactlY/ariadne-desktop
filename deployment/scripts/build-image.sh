#!/usr/bin/env bash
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
{
  echo "# ariadne-desktop build manifest (written by scripts/build-image.sh)"
  echo "build_date=$(date -u +%Y-%m-%dT%H:%M:%SZ)"
  echo "git_commit=$(git -C "${REPO_ROOT}" rev-parse HEAD 2>/dev/null || echo unknown)"
  echo "podman_version=$(podman --version)"
  echo "image_ref=${IMAGE}"
  echo "image_digest=$(podman image inspect "${IMAGE}" --format '{{.Digest}}' 2>/dev/null || echo unknown)"
  echo "base_image=$(podman image inspect "${IMAGE}" --format '{{.FromImage}}' 2>/dev/null || echo unknown)"
} > "${MANIFEST}"

echo ">> manifest:"
cat "${MANIFEST}"
echo ">> done: ${IMAGE}"
