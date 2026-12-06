#!/usr/bin/env bash
set -Eeuo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/lib/common.sh"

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
After launching, the script waits for each HTTP service's /healthz endpoint.
Set PORTAL_STARTUP_TIMEOUT_SECONDS to change the default 30 second timeout.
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

component_pid() {
  local wanted="$1" index
  for index in "${!names[@]}"; do
    if [[ "${names[$index]}" == "$wanted" ]]; then
      echo "${pids[$index]}"
      return 0
    fi
  done
  return 1
}

local_http_host() {
  case "$1" in
    ''|0.0.0.0|::) echo 127.0.0.1 ;;
    *) echo "$1" ;;
  esac
}

wait_for_health() {
  local name="$1" url="$2" pid timeout deadline
  pid="$(component_pid "$name")"
  timeout="${PORTAL_STARTUP_TIMEOUT_SECONDS:-30}"
  [[ "$timeout" =~ ^[0-9]+$ ]] || lumin_die "PORTAL_STARTUP_TIMEOUT_SECONDS must be an integer"
  deadline=$((SECONDS + timeout))
  while (( SECONDS <= deadline )); do
    if ! kill -0 "$pid" 2>/dev/null; then
      echo "$name stopped before /healthz became available" >&2
      return 1
    fi
    if curl --silent --show-error --fail --max-time 1 --output /dev/null "$url" 2>/dev/null; then
      echo "$name healthy: $url"
      return 0
    fi
    sleep 0.25
  done
  echo "$name did not become healthy within ${timeout}s: $url" >&2
  return 1
}

start_component kline-service start_kline_service.sh
start_component trade-backend start_trade_backend.sh
start_component admin-backend start_admin_backend.sh
start_component ops-monitor-agent start_ops_monitor_agent.sh
if (( single_port == 0 )); then
  start_component trade-web start_trade_web.sh
  start_component admin-web start_admin_web.sh
fi

trade_host="$(local_http_host "$(lumin_toml_value "$LUMIN_ROOT_DIR/config/trade_backend.toml" host | tr -d '"' | xargs)")"
trade_port="$(lumin_toml_value "$LUMIN_ROOT_DIR/config/trade_backend.toml" port | tr -d '"' | xargs)"
admin_host="$(local_http_host "$(lumin_toml_value "$LUMIN_ROOT_DIR/config/admin_backend.toml" host | tr -d '"' | xargs)")"
admin_port="$(lumin_toml_value "$LUMIN_ROOT_DIR/config/admin_backend.toml" port | tr -d '"' | xargs)"
kline_host="$(local_http_host "$(lumin_toml_value "$LUMIN_ROOT_DIR/config/kline_service.toml" host | tr -d '"' | xargs)")"
kline_port="$(lumin_toml_value "$LUMIN_ROOT_DIR/config/kline_service.toml" port | tr -d '"' | xargs)"
ops_host="$(local_http_host "$(lumin_toml_value "$LUMIN_ROOT_DIR/config/ops_monitor_agent.toml" host | tr -d '"' | xargs)")"
ops_port="$(lumin_toml_value "$LUMIN_ROOT_DIR/config/ops_monitor_agent.toml" port | tr -d '"' | xargs)"
lumin_require_command curl
wait_for_health kline-service "http://${kline_host}:${kline_port}/healthz"
wait_for_health trade-backend "http://${trade_host}:${trade_port}/healthz"
wait_for_health admin-backend "http://${admin_host}:${admin_port}/healthz"
wait_for_health ops-monitor-agent "http://${ops_host}:${ops_port}/healthz"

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
