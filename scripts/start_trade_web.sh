#!/usr/bin/env bash
set -Eeuo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/lib/common.sh"

APP_DIR="$LUMIN_ROOT_DIR/modules/portal/frontend/trade-web"
BIN="$APP_DIR/node_modules/.bin/vite"
lumin_require_command node
lumin_require_executable "$BIN"

export HOST="${HOST:-0.0.0.0}"
export PORT="${TRADE_WEB_PORT:-${PORT:-9990}}"
export VITE_API_MODE="${VITE_API_MODE:-mock}"
export VITE_API_BASE="${VITE_API_BASE:-http://127.0.0.1:19990}"
export VITE_WS_URL="${VITE_WS_URL:-ws://127.0.0.1:19990/ws}"

cd "$APP_DIR"
echo "trade-web (${VITE_API_MODE}) listening on http://localhost:${PORT}"
exec "$BIN" --host "$HOST" --port "$PORT" "$@"
