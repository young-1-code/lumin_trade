#!/usr/bin/env bash
set -Eeuo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/lib/common.sh"

APP_DIR="$LUMIN_ROOT_DIR/modules/portal/backend/trade-backend"
BIN="$APP_DIR/node_modules/.bin/tsx"
lumin_require_command node
lumin_require_executable "$BIN"

export HOST="${HOST:-0.0.0.0}"
export PORT="${TRADE_BACKEND_PORT:-${PORT:-19990}}"
export MARKET_REPLAY="${MARKET_REPLAY:-0}"

cd "$APP_DIR"
echo "trade-backend listening on http://${HOST}:${PORT}"
exec "$BIN" watch src/main.ts "$@"
