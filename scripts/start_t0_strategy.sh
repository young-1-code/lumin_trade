#!/usr/bin/env bash
set -Eeuo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/lib/common.sh"

lumin_setup_shared_memory_prefix

SOURCE_DIR="$LUMIN_ROOT_DIR/modules/t0_strategy"
BUILD_DIR="${LUMIN_T0_BUILD_DIR:-/tmp/lumin_t0_build}"
BINARY="$BUILD_DIR/lumin_t0_strategy_process"
CONFIG_FILE="${LUMIN_CONFIG_FILE:-$LUMIN_ROOT_DIR/config/t0_strategy.toml}"

lumin_cmake_build "$SOURCE_DIR" "$BUILD_DIR" -DLUMIN_T0_BUILD_TESTS=OFF
lumin_require_executable "$BINARY"
lumin_require_file "$CONFIG_FILE"

if [[ "${1:-}" == "--help" || "${1:-}" == "--self-check" ]]; then
  exec "$BINARY" "$@"
fi

cd "$LUMIN_ROOT_DIR"
echo "lumin_t0_strategy_process using $CONFIG_FILE"
exec "$BINARY" --config "$CONFIG_FILE"
