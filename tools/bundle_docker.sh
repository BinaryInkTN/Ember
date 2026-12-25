#!/usr/bin/env bash
# Build and bundle Community Chat on Ubuntu 22.04 (glibc 2.35) inside Docker.
#
# Usage:
#   tools/bundle_docker.sh                       # appimage, deb, tar.gz
#   tools/bundle_docker.sh --format deb,tar.gz   # extra args go to aroma bundle
#   AROMA_BUNDLE_FORMATS=deb,tar.gz tools/bundle_docker.sh
#
# Set DOCKER_HOST to use a rootless/user Docker daemon, e.g.:
#   DOCKER_HOST=unix:///run/user/1000/docker.sock tools/bundle_docker.sh
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
REPO_ROOT="$(cd "$PROJECT_DIR/../.." && pwd)"
DOCKER="${DOCKER:-docker}"
IMAGE="${IMAGE:-aroma-community-chat-bundle:ubuntu22.04}"
OUT_DIR="${OUT_DIR:-$PROJECT_DIR/dist}"

if [ "${REBUILD_IMAGE:-0}" = "1" ] || ! "$DOCKER" image inspect "$IMAGE" >/dev/null 2>&1; then
    echo ">> Building Ubuntu 22.04 bundle image ($IMAGE)..."
    "$DOCKER" build --network=host -t "$IMAGE" - < "$SCRIPT_DIR/Dockerfile.bundle"
fi

mkdir -p "$OUT_DIR"
BUILD_DIR="$(mktemp -d "${TMPDIR:-/tmp}/aroma-chat-build.XXXXXX")"
cleanup() {
    rm -rf "$BUILD_DIR"
}
trap cleanup EXIT

ARGS=()
if [ -n "${AROMA_BUNDLE_FORMATS:-}" ]; then
    ARGS+=(--format "$AROMA_BUNDLE_FORMATS")
fi
if [ "$#" -gt 0 ]; then
    ARGS+=("$@")
fi

"$DOCKER" run --rm --network=host \
    -e AROMA_SDK_PATH="$REPO_ROOT" \
    -v "$REPO_ROOT:$REPO_ROOT" \
    -v "$BUILD_DIR:$PROJECT_DIR/build" \
    -v "$OUT_DIR:$OUT_DIR" \
    -w "$PROJECT_DIR" \
    "$IMAGE" \
    python3 "$REPO_ROOT/tools/cli/aroma.py" bundle linux \
        --out "$OUT_DIR" "${ARGS[@]}"
