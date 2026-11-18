#!/usr/bin/env bash
set -Eeuo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/lib/common.sh"

SOURCE_DIR="$LUMIN_ROOT_DIR/modules/gateway"
BUILD_DIR="${LUMIN_GATEWAY_BUILD_DIR:-/tmp/lumin_gateway_build}"
BINARY="$BUILD_DIR/lumin-query-gw"
CONFIG_FILE="${LUMIN_CONFIG_FILE:-$LUMIN_ROOT_DIR/config/query_gateway.toml}"

lumin_setup_shared_memory_prefix
lumin_cmake_build "$SOURCE_DIR" "$BUILD_DIR" -DLUMIN_GATEWAY_BUILD_TESTS=OFF
lumin_require_executable "$BINARY"
lumin_require_file "$CONFIG_FILE"

if [[ "${1:-}" == "--help" || "${1:-}" == "--self-check" ]]; then
  exec "$BINARY" "$@"
fi

cd "$LUMIN_ROOT_DIR"
echo "lumin-query-gw using $CONFIG_FILE"
exec "$BINARY" --config "$CONFIG_FILE"
