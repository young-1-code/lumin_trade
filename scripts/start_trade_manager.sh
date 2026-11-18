#!/usr/bin/env bash
set -Eeuo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/lib/common.sh"

SOURCE_DIR="$LUMIN_ROOT_DIR/modules/trade_manager"
BUILD_DIR="${LUMIN_TRADE_MANAGER_BUILD_DIR:-/tmp/lumin_trade_manager_build}"
BINARY="$BUILD_DIR/lumin-trade-manager"
CONFIG_FILE="${LUMIN_CONFIG_FILE:-$LUMIN_ROOT_DIR/config/trade_manager.toml}"

lumin_setup_shared_memory_prefix
lumin_cmake_build "$SOURCE_DIR" "$BUILD_DIR" -DLUMIN_TRADE_MANAGER_BUILD_TESTS=OFF
lumin_require_executable "$BINARY"
lumin_require_file "$CONFIG_FILE"

cd "$LUMIN_ROOT_DIR"
echo "lumin-trade-manager using $CONFIG_FILE"
exec "$BINARY" --config "$CONFIG_FILE"
