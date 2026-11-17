#!/usr/bin/env bash
set -Eeuo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/lib/common.sh"

SOURCE_DIR="$LUMIN_ROOT_DIR/modules/market_data"
BUILD_DIR="${LUMIN_MARKET_DATA_BUILD_DIR:-/tmp/lumin_market_data_build}"
BINARY="$BUILD_DIR/lumin-market-data"
SNAPSHOTS="${LUMIN_MD_SNAPSHOTS:-$LUMIN_ROOT_DIR/data/market_data/snapshots.csv}"
SIGNALS="${LUMIN_MD_SIGNALS:-$LUMIN_ROOT_DIR/data/market_data/signals.jsonl}"

lumin_setup_shared_memory_prefix
lumin_require_file "$SNAPSHOTS"
lumin_require_file "$SIGNALS"
lumin_cmake_build "$SOURCE_DIR" "$BUILD_DIR" -DLUMIN_MARKET_DATA_BUILD_TESTS=OFF
lumin_require_executable "$BINARY"

if [[ "${1:-}" == "--help" || "${1:-}" == "--self-check" ]]; then
  exec "$BINARY" "$@"
fi

args=(
  --replay "$SNAPSHOTS"
  --signals "$SIGNALS"
  --interval-ms "${LUMIN_MD_INTERVAL_MS:-1000}"
  --start-delay-ms "${LUMIN_MD_START_DELAY_MS:-500}"
)
if [[ -n "${LUMIN_TOPIC_SUFFIX:-}" ]]; then args+=(--topic-suffix "$LUMIN_TOPIC_SUFFIX"); fi
if [[ "${LUMIN_MD_ONCE:-0}" == "1" ]]; then args+=(--once); fi

echo "lumin-market-data replaying $SNAPSHOTS"
exec "$BINARY" "${args[@]}" "$@"
