#!/usr/bin/env bash
set -Eeuo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/lib/common.sh"

APP_DIR="$LUMIN_ROOT_DIR/modules/portal/frontend/admin-web"
BIN="$APP_DIR/node_modules/.bin/vite"
lumin_require_command node
lumin_require_executable "$BIN"

export HOST="${HOST:-0.0.0.0}"
export PORT="${ADMIN_WEB_PORT:-${PORT:-9991}}"

cd "$APP_DIR"
echo "admin-web listening on http://localhost:${PORT}"
exec "$BIN" --host "$HOST" --port "$PORT" "$@"
