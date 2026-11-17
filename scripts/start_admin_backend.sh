#!/usr/bin/env bash
set -Eeuo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/lib/common.sh"

APP_DIR="$LUMIN_ROOT_DIR/modules/portal/backend/admin-backend"
lumin_require_command node
lumin_require_file "$APP_DIR/src/server.mjs"

export HOST="${HOST:-127.0.0.1}"
export PORT="${ADMIN_BACKEND_PORT:-${PORT:-19991}}"
export ADMIN_BACKEND_ROLE="${ADMIN_BACKEND_ROLE:-all}"
export OPS_AGENT_URL="${OPS_AGENT_URL:-http://127.0.0.1:19992}"
export OPS_AGENT_SERVICE_TOKEN="${OPS_AGENT_SERVICE_TOKEN:-ops-agent-local-dev}"

cd "$APP_DIR"
echo "admin-backend (${ADMIN_BACKEND_ROLE}) listening on http://${HOST}:${PORT}"
exec node src/server.mjs "$@"
