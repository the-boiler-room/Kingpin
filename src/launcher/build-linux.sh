#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "$SCRIPT_DIR/../.." && pwd)"
OUT_DIR="$ROOT_DIR/build-linux"
mkdir -p "$OUT_DIR"

echo "Building native Linux x86_64 kpx_launcher..."
gcc -std=c11 -O2 -rdynamic -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -Wno-missing-field-initializers -Wno-format-truncation \
    -D_POSIX_C_SOURCE=200809L -D_GNU_SOURCE \
    -I"$ROOT_DIR/src/engine/qcommon" -I"$ROOT_DIR/src/engine/linux" -I"$SCRIPT_DIR" \
    "$SCRIPT_DIR/kp_launcher_linux.c" \
    "$SCRIPT_DIR/kp_launcher_maps.c" \
    "$ROOT_DIR/src/engine/linux/sys_crash.c" \
    "$ROOT_DIR/src/engine/qcommon/kp_features.c" \
    "$ROOT_DIR/src/engine/qcommon/kpx_version.c" \
    "$ROOT_DIR/src/engine/qcommon/cl_votecore.c" \
    -o "$OUT_DIR/kpx_launcher" \
    -lX11 -ldl -lpthread -lm

strip --strip-unneeded "$OUT_DIR/kpx_launcher" 2>/dev/null || true
chmod 0755 "$OUT_DIR/kpx_launcher"

echo "Built: $OUT_DIR/kpx_launcher ($(stat -c%s "$OUT_DIR/kpx_launcher") bytes)"
ldd "$OUT_DIR/kpx_launcher"
