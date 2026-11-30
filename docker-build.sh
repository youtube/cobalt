#!/usr/bin/env bash
# Yerel Docker içinde 27.lts.20 + TizenTube yamalarıyla Cobalt APK derler.
set -euo pipefail

IMAGE="${IMAGE:-cobalt-27-lts-builder:local}"
PLATFORM="${PLATFORM:-android-arm}"
BUILD_TYPE="${BUILD_TYPE:-qa}"
FAST_BUILD="${FAST_BUILD:-true}"
NINJA_TIMEOUT="${NINJA_TIMEOUT:-10h}"
WORK_DIR="${WORK_DIR:-/tmp/opencode/cobalt-docker-work}"
OUT_DIR="${OUT_DIR:-/tmp/opencode/docker_apk}"
CACHE_DIR="${CACHE_DIR:-/tmp/opencode/docker_ccache}"

mkdir -p "$WORK_DIR" "$OUT_DIR" "$CACHE_DIR"
chmod +x "$(dirname "$0")/docker/build_inside.sh"
cp "$(dirname "$0")/docker/build_inside.sh" "$WORK_DIR/build_inside.sh"

docker build -t "$IMAGE" "$(dirname "$0")"

docker run --rm --network=host \
  -e PLATFORM="$PLATFORM" \
  -e BUILD_TYPE="$BUILD_TYPE" \
  -e FAST_BUILD="$FAST_BUILD" \
  -e NINJA_TIMEOUT="$NINJA_TIMEOUT" \
  -e CCACHE_DIR=/ccache \
  -v "$WORK_DIR:/work" \
  -v "$CACHE_DIR:/ccache" \
  -v "$OUT_DIR:/out" \
  "$IMAGE" \
  bash /work/build_inside.sh

echo "====> APK hazır: $OUT_DIR/Cobalt.apk"
sha256sum "$OUT_DIR/Cobalt.apk"
