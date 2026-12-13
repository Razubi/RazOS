#!/usr/bin/env bash
set -euo pipefail

# Build on a Linux-native filesystem to avoid /mnt/c (drvfs) I/O flakiness.
# Usage: ./scripts/build_linux.sh [scons args...]
# Example: ./scripts/build_linux.sh run

SRC_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DST_DIR="${RAZOS_BUILD_DIR:-/run/user/$(id -u)/razos}"
TOOLCHAIN="${RAZOS_TOOLCHAIN:-$SRC_DIR/../.toolchains}"

mkdir -p "$DST_DIR"
rsync -a --delete   --exclude build/ --exclude .git/ --exclude .wsltmp/ --exclude .sconsign.dblite   "$SRC_DIR/" "$DST_DIR/"

mkdir -p "$DST_DIR/.wsltmp"
export TMPDIR="$DST_DIR/.wsltmp" TMP="$DST_DIR/.wsltmp" TEMP="$DST_DIR/.wsltmp"

cd "$DST_DIR"
scons toolchain="$TOOLCHAIN" "$@"

# Copy image/artifacts back to the source tree for convenience.
if [ -d "$DST_DIR/build" ]; then
  mkdir -p "$SRC_DIR/build"
  rsync -a "$DST_DIR/build/" "$SRC_DIR/build/"
fi
