#!/usr/bin/env bash
set -Eeuo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

if [[ "${1:-}" == "--help" || "${1:-}" == "-h" ]]; then
  cat <<'MSG'
usage: scripts/start_portal.sh
Starts trade-backend, admin-backend, ops-monitor-agent, trade-web and admin-web.
Use TRADE_BACKEND_PORT, ADMIN_BACKEND_PORT, OPS_AGENT_PORT, TRADE_WEB_PORT and
ADMIN_WEB_PORT to override individual ports.
MSG
  exit 0
fi

# PORT is a useful override for an individual launcher, but would make all
# five children collide when the aggregate launcher inherits it.
unset PORT

pids=()
names=()
cleanup() {
  trap - EXIT INT TERM
  for pid in "${pids[@]:-}"; do kill -TERM "$pid" 2>/dev/null || true; done
  for pid in "${pids[@]:-}"; do wait "$pid" 2>/dev/null || true; done
}
trap cleanup EXIT INT TERM

start_component() {
  local name="$1"
  local script="$2"
  echo "starting $name"
  "$SCRIPT_DIR/$script" &
  pids+=("$!")
  names+=("$name")
}

start_component trade-backend start_trade_backend.sh
start_component admin-backend start_admin_backend.sh
start_component ops-monitor-agent start_ops_monitor_agent.sh
start_component trade-web start_trade_web.sh
start_component admin-web start_admin_web.sh

cat <<MSG
portal stack started. Endpoints:
  trade-web:       http://localhost:${TRADE_WEB_PORT:-${PORT:-9990}}
  admin-web:       http://localhost:${ADMIN_WEB_PORT:-${PORT:-9991}}
  trade-backend:   http://127.0.0.1:${TRADE_BACKEND_PORT:-${PORT:-19990}}
  admin-backend:   http://127.0.0.1:${ADMIN_BACKEND_PORT:-${PORT:-19991}}
  ops-monitor:     http://127.0.0.1:${OPS_AGENT_PORT:-${PORT:-19992}}
Press Ctrl-C to stop all portal processes.
MSG

while :; do
  for index in "${!pids[@]}"; do
    if ! kill -0 "${pids[$index]}" 2>/dev/null; then
      echo "${names[$index]} stopped unexpectedly" >&2
      exit 1
    fi
  done
  sleep 1
done
