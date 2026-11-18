#!/usr/bin/env bash
set -Eeuo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

if [[ "${1:-}" == "--help" || "${1:-}" == "-h" ]]; then
  cat <<'MSG'
usage: scripts/start_portal.sh
Starts trade-backend, admin-backend, ops-monitor-agent, trade-web and admin-web.
Edit config/trade_backend.toml, config/admin_backend.toml, config/ops_monitor_agent.toml,
config/trade_web.toml and config/admin_web.toml to change ports.
MSG
  exit 0
fi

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
  trade-web:       configured by config/trade_web.toml
  admin-web:       configured by config/admin_web.toml
  trade-backend:   configured by config/trade_backend.toml
  admin-backend:   configured by config/admin_backend.toml
  ops-monitor:     configured by config/ops_monitor_agent.toml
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
