#!/usr/bin/env bash
set -Eeuo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/lib/common.sh"

SOURCE_DIR="$LUMIN_ROOT_DIR/modules/market_data"
BUILD_DIR="${LUMIN_MARKET_DATA_BUILD_DIR:-/tmp/lumin_market_data_build}"
BINARY="$BUILD_DIR/lumin-market-data"
CONFIG_FILE="${LUMIN_CONFIG_FILE:-$LUMIN_ROOT_DIR/config/market_data.toml}"

lumin_setup_shared_memory_prefix
lumin_require_file "$CONFIG_FILE"
lumin_cmake_build "$SOURCE_DIR" "$BUILD_DIR" -DLUMIN_MARKET_DATA_BUILD_TESTS=OFF
lumin_require_executable "$BINARY"

if [[ "${1:-}" == "--help" || "${1:-}" == "--self-check" ]]; then
  exec "$BINARY" "$@"
fi

cd "$LUMIN_ROOT_DIR"
echo "lumin-market-data using $CONFIG_FILE"
exec "$BINARY" --config "$CONFIG_FILE"
