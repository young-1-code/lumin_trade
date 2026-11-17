#!/usr/bin/env bash
set -Eeuo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/lib/common.sh"

SOURCE_DIR="$LUMIN_ROOT_DIR/modules/t0_strategy"
BUILD_DIR="${LUMIN_T0_BUILD_DIR:-/tmp/lumin_t0_build}"
BINARY="$BUILD_DIR/lumin_t0_strategy_process"

lumin_cmake_build "$SOURCE_DIR" "$BUILD_DIR" -DLUMIN_T0_BUILD_TESTS=OFF
lumin_require_executable "$BINARY"

echo "lumin_t0_strategy_process starting"
exec "$BINARY" "$@"
