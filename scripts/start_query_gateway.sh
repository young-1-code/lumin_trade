#!/usr/bin/env bash
set -Eeuo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/lib/common.sh"

SOURCE_DIR="$LUMIN_ROOT_DIR/modules/gateway"
BUILD_DIR="${LUMIN_GATEWAY_BUILD_DIR:-/tmp/lumin_gateway_build}"
BINARY="$BUILD_DIR/lumin-query-gw"

lumin_setup_shared_memory_prefix
lumin_cmake_build "$SOURCE_DIR" "$BUILD_DIR" -DLUMIN_GATEWAY_BUILD_TESTS=OFF
lumin_require_executable "$BINARY"

if [[ "${1:-}" == "--help" || "${1:-}" == "--self-check" ]]; then
  exec "$BINARY" "$@"
fi

args=()
if [[ -n "${LUMIN_TOPIC_SUFFIX:-}" ]]; then args+=(--topic-suffix "$LUMIN_TOPIC_SUFFIX"); fi
if [[ -n "${LUMIN_QUERY_GATEWAY_GRPC_ADDR:-}" ]]; then
  args+=(--grpc-addr "$LUMIN_QUERY_GATEWAY_GRPC_ADDR")
fi

echo "lumin-query-gw starting (suffix=${LUMIN_TOPIC_SUFFIX:-default})"
exec "$BINARY" "${args[@]}" "$@"
