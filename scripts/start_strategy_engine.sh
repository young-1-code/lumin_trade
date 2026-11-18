#!/usr/bin/env bash
set -Eeuo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/lib/common.sh"

SOURCE_DIR="$LUMIN_ROOT_DIR/modules/strategy_engine"
BUILD_DIR="${LUMIN_STRATEGY_BUILD_DIR:-/tmp/lumin_strategy_engine_build}"
BINARY="$BUILD_DIR/lumin-strategy-engine"
CONFIG_FILE="${LUMIN_CONFIG_FILE:-$LUMIN_ROOT_DIR/config/strategy_engine.toml}"

lumin_setup_shared_memory_prefix
lumin_cmake_build "$SOURCE_DIR" "$BUILD_DIR" -DLUMIN_STRATEGY_BUILD_TESTS=OFF
lumin_require_executable "$BINARY"
lumin_require_file "$CONFIG_FILE"

if [[ "${1:-}" == "--help" || "${1:-}" == "--self-check" ]]; then
  exec "$BINARY" "$@"
fi

cd "$LUMIN_ROOT_DIR"
echo "lumin-strategy-engine using $CONFIG_FILE"
exec "$BINARY" --config "$CONFIG_FILE"
