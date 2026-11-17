#!/usr/bin/env bash
set -Eeuo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/lib/common.sh"

SOURCE_DIR="$LUMIN_ROOT_DIR/modules/strategy_engine"
BUILD_DIR="${LUMIN_STRATEGY_BUILD_DIR:-/tmp/lumin_strategy_engine_build}"
BINARY="$BUILD_DIR/lumin-strategy-engine"

lumin_setup_shared_memory_prefix
lumin_cmake_build "$SOURCE_DIR" "$BUILD_DIR" -DLUMIN_STRATEGY_BUILD_TESTS=OFF
lumin_require_executable "$BINARY"

if [[ "${1:-}" == "--help" || "${1:-}" == "--self-check" ]]; then
  exec "$BINARY" "$@"
fi

args=()
if [[ "${LUMIN_STRATEGY_SHARED:-1}" == "1" ]]; then args+=(--shared); fi
if [[ -n "${LUMIN_TOPIC_SUFFIX:-}" ]]; then args+=(--topic-suffix "$LUMIN_TOPIC_SUFFIX"); fi

echo "lumin-strategy-engine starting (shared=${LUMIN_STRATEGY_SHARED:-1})"
exec "$BINARY" "${args[@]}" "$@"
