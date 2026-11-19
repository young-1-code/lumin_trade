#!/usr/bin/env bash
set -Eeuo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/lib/common.sh"

if [[ "${1:-}" == "--help" || "${1:-}" == "-h" ]]; then
  cat <<'MSG'
usage: scripts/start_trading_core.sh
Starts trade-manager, market-data, strategy-engine, optional T0, trade-gateway and query-gateway in dependency order.
Edit config/*.toml to isolate a parallel Shared-memory run or change service parameters.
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
  sleep "${LUMIN_CORE_START_GAP_SECONDS:-0.5}"
}

start_component trade-manager start_trade_manager.sh
start_component market-data start_market_data.sh
start_component strategy-engine start_strategy_engine.sh
if grep -Eq '^[[:space:]]*t0_enabled[[:space:]]*=[[:space:]]*true([[:space:]]*#.*)?$' \
    "$LUMIN_ROOT_DIR/config/trade_manager.toml" && \
   grep -Eq '^[[:space:]]*t0_enabled[[:space:]]*=[[:space:]]*true([[:space:]]*#.*)?$' \
    "$LUMIN_ROOT_DIR/config/trade_gateway.toml"; then
  start_component t0-strategy start_t0_strategy.sh
fi
start_component trade-gateway start_trade_gateway.sh
start_component query-gateway start_query_gateway.sh

cat <<'MSG'
trading core started. Startup order: trade-manager -> market-data -> strategy-engine -> optional t0-strategy -> trade-gateway -> query-gateway.
Edit config/*.toml to change component parameters; set LUMIN_CONFIG_FILE only when selecting an alternate config file.
Press Ctrl-C to stop all trading-core processes.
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
