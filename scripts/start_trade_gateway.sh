#!/usr/bin/env bash
set -Eeuo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/lib/common.sh"

SOURCE_DIR="$LUMIN_ROOT_DIR/modules/gateway"
BUILD_DIR="${LUMIN_GATEWAY_BUILD_DIR:-/tmp/lumin_gateway_build}"
BINARY="$BUILD_DIR/lumin-trade-gw"

lumin_setup_shared_memory_prefix
lumin_cmake_build "$SOURCE_DIR" "$BUILD_DIR" -DLUMIN_GATEWAY_BUILD_TESTS=OFF
lumin_require_executable "$BINARY"

if [[ "${1:-}" == "--help" || "${1:-}" == "--self-check" ]]; then
  exec "$BINARY" "$@"
fi

args=()
if [[ -n "${LUMIN_TOPIC_SUFFIX:-}" ]]; then args+=(--topic-suffix "$LUMIN_TOPIC_SUFFIX"); fi
if [[ "${LUMIN_GATEWAY_DEMO:-0}" == "1" ]]; then args+=(--demo); fi
if [[ "${LUMIN_GATEWAY_MEMORY_STATE:-1}" == "1" ]]; then
  args+=(--memory-state)
elif [[ -n "${LUMIN_GATEWAY_CONFIG:-}" ]]; then
  args+=(--config "$LUMIN_GATEWAY_CONFIG")
fi
if [[ -n "${LUMIN_TRADE_GATEWAY_GRPC_ADDR:-}" ]]; then
  args+=(--grpc-addr "$LUMIN_TRADE_GATEWAY_GRPC_ADDR")
fi

echo "lumin-trade-gw starting (suffix=${LUMIN_TOPIC_SUFFIX:-default})"
exec "$BINARY" "${args[@]}" "$@"
