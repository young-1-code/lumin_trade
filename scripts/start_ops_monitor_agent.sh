#!/usr/bin/env bash
set -Eeuo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/lib/common.sh"

APP_DIR="$LUMIN_ROOT_DIR/modules/ops/monitor_agent"
CONFIG_FILE="${LUMIN_CONFIG_FILE:-$LUMIN_ROOT_DIR/config/ops_monitor_agent.toml}"
lumin_require_file "$APP_DIR/ops_monitor_agent/server.py"
lumin_require_file "$CONFIG_FILE"

PYTHON_BIN="${PYTHON_BIN:-}"
if [[ -z "$PYTHON_BIN" ]]; then
  if command -v python3 >/dev/null 2>&1; then PYTHON_BIN=python3
  elif command -v python >/dev/null 2>&1; then PYTHON_BIN=python
  else lumin_die "missing command: python3 or python"; fi
fi
lumin_require_command "$PYTHON_BIN"

export LUMIN_CONFIG_FILE="$CONFIG_FILE"
export PYTHONPATH="$APP_DIR${PYTHONPATH:+:$PYTHONPATH}"

cd "$APP_DIR"
echo "ops-monitor-agent using $CONFIG_FILE"
exec "$PYTHON_BIN" -m ops_monitor_agent.server
