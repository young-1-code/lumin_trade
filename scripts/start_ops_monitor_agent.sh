#!/usr/bin/env bash
set -Eeuo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/lib/common.sh"

APP_DIR="$LUMIN_ROOT_DIR/modules/ops/monitor_agent"
lumin_require_file "$APP_DIR/ops_monitor_agent/server.py"

PYTHON_BIN="${PYTHON_BIN:-}"
if [[ -z "$PYTHON_BIN" ]]; then
  if command -v python3 >/dev/null 2>&1; then PYTHON_BIN=python3
  elif command -v python >/dev/null 2>&1; then PYTHON_BIN=python
  else lumin_die "missing command: python3 or python"; fi
fi
lumin_require_command "$PYTHON_BIN"

export HOST="${HOST:-127.0.0.1}"
export PORT="${OPS_AGENT_PORT:-${PORT:-19992}}"
export OPS_AGENT_ENABLE_AI="${OPS_AGENT_ENABLE_AI:-false}"
export ADMIN_BACKEND_URL="${ADMIN_BACKEND_URL:-http://127.0.0.1:19991}"
export OPS_AGENT_SERVICE_TOKEN="${OPS_AGENT_SERVICE_TOKEN:-ops-agent-local-dev}"
export PYTHONPATH="$APP_DIR${PYTHONPATH:+:$PYTHONPATH}"

cd "$APP_DIR"
echo "ops-monitor-agent listening on http://${HOST}:${PORT}"
exec "$PYTHON_BIN" -m ops_monitor_agent.server "$@"
