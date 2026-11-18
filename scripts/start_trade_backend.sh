#!/usr/bin/env bash
set -Eeuo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/lib/common.sh"

APP_DIR="$LUMIN_ROOT_DIR/modules/portal/backend/trade-backend"
BIN="$APP_DIR/node_modules/.bin/tsx"
CONFIG_FILE="${LUMIN_CONFIG_FILE:-$LUMIN_ROOT_DIR/config/trade_backend.toml}"
lumin_require_command node
lumin_require_executable "$BIN"
lumin_require_file "$CONFIG_FILE"

export LUMIN_CONFIG_FILE="$CONFIG_FILE"

cd "$APP_DIR"
echo "trade-backend using $CONFIG_FILE"
exec node --import tsx/esm src/main.ts
