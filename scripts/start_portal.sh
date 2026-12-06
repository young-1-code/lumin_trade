#!/usr/bin/env bash
set -Eeuo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

single_port=0
if [[ "${1:-}" == "--single-port" ]]; then
  single_port=1
  shift
fi

if [[ "${1:-}" == "--help" || "${1:-}" == "-h" ]]; then
  cat <<'MSG'
usage: scripts/start_portal.sh [--single-port]
Starts the portal stack. With --single-port, only the two BFF processes are
started for the browser; each BFF serves its built SPA, API and WebSocket on its
configured port. The internal kline-service and ops-monitor-agent run in both
modes; neither is a browser entry point.
Edit config/trade_backend.toml, config/admin_backend.toml, config/kline_service.toml,
config/ops_monitor_agent.toml, config/trade_web.toml and config/admin_web.toml to change ports.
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

start_component kline-service start_kline_service.sh
start_component trade-backend start_trade_backend.sh
start_component admin-backend start_admin_backend.sh
start_component ops-monitor-agent start_ops_monitor_agent.sh
if (( single_port == 0 )); then
  start_component trade-web start_trade_web.sh
  start_component admin-web start_admin_web.sh
fi

if (( single_port == 1 )); then
  cat <<MSG
portal single-port stack started. Endpoints:
  trade portal: configured by config/trade_backend.toml (page + API + WebSocket)
  admin portal: configured by config/admin_backend.toml (page + API)
  kline service: configured by config/kline_service.toml (internal)
  ops monitor:  configured by config/ops_monitor_agent.toml (internal)
Build both frontend dist directories before starting.
MSG
else
  cat <<MSG
portal development stack started. Endpoints:
  trade-web:       configured by config/trade_web.toml
  admin-web:       configured by config/admin_web.toml
  trade-backend:   configured by config/trade_backend.toml
  admin-backend:   configured by config/admin_backend.toml
  kline-service:   configured by config/kline_service.toml (internal)
  ops-monitor:     configured by config/ops_monitor_agent.toml
Press Ctrl-C to stop all portal processes.
MSG
fi

while :; do
  for index in "${!pids[@]}"; do
    if ! kill -0 "${pids[$index]}" 2>/dev/null; then
      echo "${names[$index]} stopped unexpectedly" >&2
      exit 1
    fi
  done
  sleep 1
done
