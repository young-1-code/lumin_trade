#!/usr/bin/env bash
set -Eeuo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/lib/common.sh"

if [[ "${1:-}" == "--help" || "${1:-}" == "-h" ]]; then
  cat <<'MSG'
usage: scripts/start_trading_core.sh
Starts trade-manager, market-data, strategy-engine, optional T0, trade-gateway and query-gateway in dependency order.
Edit config/*.toml to isolate a parallel Shared-memory run or change service parameters.
Use LUMIN_*_CONFIG_FILE variables to select per-process TOML files; LUMIN_CONFIG_FILE remains a uniform override.
MSG
  exit 0
fi

pids=()
names=()

# A single LUMIN_CONFIG_FILE is kept as a convenient legacy override for
# launching a one-off homogeneous fixture.  The core supervisor has several
# different TOML contracts, so component-specific overrides take precedence
# and each child receives its own resolved path.
CORE_CONFIG_OVERRIDE="${LUMIN_CONFIG_FILE:-}"
TRADE_MANAGER_CONFIG_FILE="${LUMIN_TRADE_MANAGER_CONFIG_FILE:-${CORE_CONFIG_OVERRIDE:-$LUMIN_ROOT_DIR/config/trade_manager.toml}}"
MARKET_DATA_CONFIG_FILE="${LUMIN_MARKET_DATA_CONFIG_FILE:-${CORE_CONFIG_OVERRIDE:-$LUMIN_ROOT_DIR/config/market_data.toml}}"
STRATEGY_CONFIG_FILE="${LUMIN_STRATEGY_CONFIG_FILE:-${CORE_CONFIG_OVERRIDE:-$LUMIN_ROOT_DIR/config/strategy_engine.toml}}"
T0_CONFIG_FILE="${LUMIN_T0_CONFIG_FILE:-${CORE_CONFIG_OVERRIDE:-$LUMIN_ROOT_DIR/config/t0_strategy.toml}}"
TRADE_GATEWAY_CONFIG_FILE="${LUMIN_TRADE_GATEWAY_CONFIG_FILE:-${CORE_CONFIG_OVERRIDE:-$LUMIN_ROOT_DIR/config/trade_gateway.toml}}"
QUERY_GATEWAY_CONFIG_FILE="${LUMIN_QUERY_GATEWAY_CONFIG_FILE:-${CORE_CONFIG_OVERRIDE:-$LUMIN_ROOT_DIR/config/query_gateway.toml}}"

for config_file in \
  "$TRADE_MANAGER_CONFIG_FILE" "$MARKET_DATA_CONFIG_FILE" "$STRATEGY_CONFIG_FILE" \
  "$T0_CONFIG_FILE" "$TRADE_GATEWAY_CONFIG_FILE" "$QUERY_GATEWAY_CONFIG_FILE"; do
  lumin_require_file "$config_file"
done

lumin_validate_core_configs \
  "$TRADE_MANAGER_CONFIG_FILE" "$MARKET_DATA_CONFIG_FILE" "$STRATEGY_CONFIG_FILE" \
  "$T0_CONFIG_FILE" "$TRADE_GATEWAY_CONFIG_FILE" "$QUERY_GATEWAY_CONFIG_FILE"

cleanup() {
  trap - EXIT INT TERM
  for pid in "${pids[@]:-}"; do kill -TERM "$pid" 2>/dev/null || true; done
  for pid in "${pids[@]:-}"; do wait "$pid" 2>/dev/null || true; done
}
trap cleanup EXIT INT TERM

start_component() {
  local name="$1"
  local script="$2"
  local config_file="$3"
  echo "starting $name"
  LUMIN_CONFIG_FILE="$config_file" "$SCRIPT_DIR/$script" &
  pids+=("$!")
  names+=("$name")
  sleep "${LUMIN_CORE_START_GAP_SECONDS:-0.5}"
}

start_component trade-manager start_trade_manager.sh "$TRADE_MANAGER_CONFIG_FILE"
start_component market-data start_market_data.sh "$MARKET_DATA_CONFIG_FILE"
start_component strategy-engine start_strategy_engine.sh "$STRATEGY_CONFIG_FILE"
if grep -Eq '^[[:space:]]*t0_enabled[[:space:]]*=[[:space:]]*true([[:space:]]*#.*)?$' \
    "$TRADE_MANAGER_CONFIG_FILE" && \
   grep -Eq '^[[:space:]]*t0_enabled[[:space:]]*=[[:space:]]*true([[:space:]]*#.*)?$' \
    "$TRADE_GATEWAY_CONFIG_FILE"; then
  start_component t0-strategy start_t0_strategy.sh "$T0_CONFIG_FILE"
fi
start_component trade-gateway start_trade_gateway.sh "$TRADE_GATEWAY_CONFIG_FILE"
start_component query-gateway start_query_gateway.sh "$QUERY_GATEWAY_CONFIG_FILE"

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
