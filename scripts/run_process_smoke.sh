#!/usr/bin/env bash
# Run the process-level MVP smoke chain with real Shared byte_channel IPC.
set -Eeuo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${LUMIN_PROCESS_SMOKE_BUILD_DIR:-/tmp/lumin_process_smoke_build}"
LOCK_DIR="${LUMIN_PROCESS_SMOKE_LOCK_DIR:-${BUILD_DIR}.lock}"
MARKET_BUILD="${BUILD_DIR}/market_data"
GATEWAY_BUILD="${BUILD_DIR}/gateway"
STRATEGY_BUILD="${BUILD_DIR}/strategy_engine"
TRADE_MANAGER_BUILD="${BUILD_DIR}/trade_manager"
LOG_DIR="${BUILD_DIR}/logs"
CONFIG_DIR="${BUILD_DIR}/config"
SUFFIX="${LUMIN_MVP_TOPIC_SUFFIX:---mvp-$$}"
BFF_DIR="${LUMIN_BFF_DIR:-${ROOT_DIR}/modules/portal/backend/trade-backend}"
BFF_PORT="${LUMIN_MVP_BFF_PORT:-19993}"
BFF_ENABLED="${LUMIN_MVP_BFF:-0}"
BFF_SUMMARY=""
if [[ "$BFF_ENABLED" == "1" ]]; then
  BFF_SUMMARY="trade-backend REST/WS parent-order smoke enabled"
fi

# The smoke chain rewrites its build, config, and log directories.  Refuse a
# second run against the same directory instead of letting concurrent runs
# overwrite each other's binaries and fixtures.  Callers that need parallel
# runs can provide distinct LUMIN_PROCESS_SMOKE_BUILD_DIR values (or a custom
# lock path).
acquire_lock() {
  mkdir -p "$(dirname "$LOCK_DIR")"
  if mkdir "$LOCK_DIR" 2>/dev/null; then
    printf '%s\n' "$$" >"$LOCK_DIR/pid"
    return 0
  fi
  local owner_pid=""
  if [[ -f "$LOCK_DIR/pid" ]]; then
    owner_pid="$(cat "$LOCK_DIR/pid" 2>/dev/null || true)"
  fi
  if [[ "$owner_pid" =~ ^[0-9]+$ ]] && kill -0 "$owner_pid" 2>/dev/null; then
    echo "error: process smoke is already running for $BUILD_DIR (pid $owner_pid); set LUMIN_PROCESS_SMOKE_BUILD_DIR for a separate run" >&2
  else
    echo "error: process smoke lock exists at $LOCK_DIR; remove it if no smoke process is running" >&2
  fi
  exit 2
}

release_lock() {
  rm -rf "$LOCK_DIR"
}

acquire_lock
trap release_lock EXIT

# byte_channel maps Shared channels through regular files. Linux keeps the
# historical /dev/shm location; macOS uses a writable temporary directory.
# All child processes inherit the same prefix, so create/open/unlink use one
# namespace regardless of the host platform.
if [[ -z "${LUMIN_SHARED_MEMORY_PREFIX:-}" ]]; then
  if [[ "$(uname -s)" == "Linux" && -d /dev/shm && -w /dev/shm ]]; then
    export LUMIN_SHARED_MEMORY_PREFIX=/dev/shm/btchanel
  else
    export LUMIN_SHARED_MEMORY_PREFIX="${TMPDIR:-/tmp}/lumin_trade_shared"
  fi
fi
if [[ "$LUMIN_SHARED_MEMORY_PREFIX" != /* ]]; then
  echo "error: Shared IPC prefix must be an absolute path: $LUMIN_SHARED_MEMORY_PREFIX" >&2
  exit 2
fi
if ! mkdir -p "$LUMIN_SHARED_MEMORY_PREFIX" || [[ ! -d "$LUMIN_SHARED_MEMORY_PREFIX" || ! -w "$LUMIN_SHARED_MEMORY_PREFIX" ]]; then
  echo "error: Shared IPC prefix is missing or not writable: $LUMIN_SHARED_MEMORY_PREFIX" >&2
  exit 2
fi

SNAPSHOTS="${LUMIN_MVP_SNAPSHOTS:-${ROOT_DIR}/data/market_data/snapshots.csv}"
SIGNALS="${LUMIN_MVP_SIGNALS:-${ROOT_DIR}/data/market_data/signals.jsonl}"
for path in "$SNAPSHOTS" "$SIGNALS"; do
  if [[ ! -f "$path" ]]; then
    echo "error: replay fixture not found: $path" >&2
    exit 2
  fi
done

cmake -S "${ROOT_DIR}/modules/market_data" -B "$MARKET_BUILD" -DLUMIN_MARKET_DATA_BUILD_TESTS=OFF
cmake --build "$MARKET_BUILD" -j"${LUMIN_BUILD_JOBS:-2}"
cmake -S "${ROOT_DIR}/modules/gateway" -B "$GATEWAY_BUILD" -DLUMIN_GATEWAY_BUILD_TESTS=OFF
cmake --build "$GATEWAY_BUILD" -j"${LUMIN_BUILD_JOBS:-2}"
cmake -S "${ROOT_DIR}/modules/strategy_engine" -B "$STRATEGY_BUILD" -DLUMIN_STRATEGY_BUILD_TESTS=OFF
cmake --build "$STRATEGY_BUILD" -j"${LUMIN_BUILD_JOBS:-2}"
cmake -S "${ROOT_DIR}/modules/trade_manager" -B "$TRADE_MANAGER_BUILD" -DLUMIN_TRADE_MANAGER_BUILD_TESTS=OFF
cmake --build "$TRADE_MANAGER_BUILD" -j"${LUMIN_BUILD_JOBS:-2}"

mkdir -p "$LOG_DIR" "$CONFIG_DIR"
rm -f "$LOG_DIR"/*.log

QUERY_GRPC_ADDR="${LUMIN_MVP_QUERY_GRPC_ADDR:-}"
TRADE_MANAGER_GRPC_ADDR="${LUMIN_MVP_TRADE_MANAGER_GRPC_ADDR:-}"
if [[ "$BFF_ENABLED" == "1" ]]; then
  QUERY_GRPC_ADDR="${QUERY_GRPC_ADDR:-127.0.0.1:55054}"
  TRADE_MANAGER_GRPC_ADDR="${TRADE_MANAGER_GRPC_ADDR:-127.0.0.1:55052}"
fi

# The smoke process uses the same configuration contract as the regular
# startup scripts. Test-specific values live in generated TOML files rather
# than being passed as component command-line flags.
cat >"$CONFIG_DIR/query_gateway.toml" <<EOF
mode = "shared"
topic_suffix = "$SUFFIX"
grpc_addr = "$QUERY_GRPC_ADDR"
EOF
cat >"$CONFIG_DIR/strategy_engine.toml" <<EOF
mode = "shared"
topic_suffix = "$SUFFIX"
memory_state = true
EOF
cat >"$CONFIG_DIR/trade_gateway.toml" <<EOF
mode = "shared"
topic_suffix = "$SUFFIX"
demo_mode = true
memory_state = true
env_file = "$ROOT_DIR/config/env.toml"
EOF
cat >"$CONFIG_DIR/trade_manager.toml" <<EOF
mode = "shared"
topic_suffix = "$SUFFIX"
grpc_addr = "$TRADE_MANAGER_GRPC_ADDR"
EOF
cat >"$CONFIG_DIR/market_data.toml" <<EOF
mode = "shared"
topic_suffix = "$SUFFIX"
snapshot_file = "$SNAPSHOTS"
signal_file = "$SIGNALS"
interval_ms = ${LUMIN_MVP_INTERVAL_MS:-10}
start_delay_ms = ${LUMIN_MVP_START_DELAY_MS:-500}
once = true
EOF
if [[ "$BFF_ENABLED" == "1" ]]; then
  cat >"$CONFIG_DIR/trade_backend.toml" <<EOF
host = "127.0.0.1"
port = $BFF_PORT
api_mode = "real"
market_replay = false
market_replay_interval_ms = 3000
trade_manager_grpc_addr = "$TRADE_MANAGER_GRPC_ADDR"
query_gateway_grpc_addr = "$QUERY_GRPC_ADDR"
EOF
fi
pids=()
cleanup() {
  trap - EXIT INT TERM
  for pid in "${pids[@]:-}"; do
    kill -TERM "$pid" 2>/dev/null || true
  done
  for pid in "${pids[@]:-}"; do
    wait "$pid" 2>/dev/null || true
  done
  release_lock
}
trap cleanup EXIT INT TERM

echo "[1/5] start trade_manager"
"${TRADE_MANAGER_BUILD}/lumin-trade-manager" --config "$CONFIG_DIR/trade_manager.toml" >"$LOG_DIR/trade_manager.log" 2>&1 &
pids+=("$!")
sleep 0.2

echo "[2/5] start query_gateway"
"${GATEWAY_BUILD}/lumin-query-gw" --config "$CONFIG_DIR/query_gateway.toml" >"$LOG_DIR/query.log" 2>&1 &
pids+=("$!")
sleep 0.2

echo "[3/5] start strategy_engine Shared transport"
"${STRATEGY_BUILD}/lumin-strategy-engine" --config "$CONFIG_DIR/strategy_engine.toml" >"$LOG_DIR/strategy.log" 2>&1 &
pids+=("$!")
sleep 0.2

echo "[4/5] start trade_gateway demo MockAdapter"
"${GATEWAY_BUILD}/lumin-trade-gw" --config "$CONFIG_DIR/trade_gateway.toml" >"$LOG_DIR/trade.log" 2>&1 &
pids+=("$!")

if [[ "$BFF_ENABLED" == "1" ]]; then
  # BuildAndStart() binds query_gateway asynchronously relative to the
  # process launch.  Start the BFF only after the HTTP/2 listener accepts a
  # TCP connection; otherwise its first ReportStream attempt can race the
  # listener and the parent-order WS smoke may finish before reconnect backoff
  # reaches the newly available endpoint.
  if [[ -n "$QUERY_GRPC_ADDR" ]]; then
    query_host="${QUERY_GRPC_ADDR%:*}"
    query_port="${QUERY_GRPC_ADDR##*:}"
    query_grpc_ready=0
    for _ in $(seq 1 100); do
      if (echo >/dev/tcp/"$query_host"/"$query_port") 2>/dev/null; then
        query_grpc_ready=1
        break
      fi
      sleep 0.1
    done
    if [[ "$query_grpc_ready" != "1" ]]; then
      echo "error: query_gateway gRPC endpoint did not accept TCP connections" >&2
      cat "$LOG_DIR/query.log" >&2 || true
      exit 1
    fi
  fi
  if [[ ! -x "$BFF_DIR/node_modules/.bin/tsx" ]]; then
    echo "error: BFF dependencies are missing: $BFF_DIR/node_modules/.bin/tsx" >&2
    exit 2
  fi
  echo "[5/6] start trade-backend BFF"
  (
    cd "$BFF_DIR"
    # Replace the wrapper shell so cleanup can signal the actual Fastify
    # process. Without exec, killing this background subshell leaves node
    # listening and the smoke script blocks while waiting for its child.
    exec env LUMIN_CONFIG_FILE="$CONFIG_DIR/trade_backend.toml" \
      node --import tsx/esm src/main.ts
  ) >"$LOG_DIR/bff.log" 2>&1 &
  pids+=("$!")
fi

# TradeGwApp waits for md.snapshot during init, so start the replay producer
# before waiting for the gateway ready log.  Keep a small interval so both
# consumers attach before the fixture is exhausted.
echo "[$([[ "$BFF_ENABLED" == "1" ]] && echo 6 || echo 5)/$([[ "$BFF_ENABLED" == "1" ]] && echo 6 || echo 5)] replay market_data into the live chain"
"${MARKET_BUILD}/lumin-market-data" --config "$CONFIG_DIR/market_data.toml" >"$LOG_DIR/market.log" 2>&1 &
MARKET_PID="$!"
pids+=("$MARKET_PID")

for _ in $(seq 1 100); do
  if grep -q "trade-gateway: ready" "$LOG_DIR/trade.log" && \
     grep -q "strategy-engine shared transport ready" "$LOG_DIR/strategy.log" && \
     grep -q "query-gateway: ready" "$LOG_DIR/query.log"; then
    break
  fi
  sleep 0.1
done
if ! grep -q "trade-gateway: ready" "$LOG_DIR/trade.log"; then
  echo "error: trade_gateway did not become ready" >&2
  cat "$LOG_DIR/trade.log" >&2 || true
  exit 1
fi
if ! grep -q "strategy-engine shared transport ready" "$LOG_DIR/strategy.log"; then
  echo "error: strategy_engine did not become ready" >&2
  cat "$LOG_DIR/strategy.log" >&2 || true
  exit 1
fi
if ! grep -q "query-gateway: ready" "$LOG_DIR/query.log"; then
  echo "error: query_gateway did not become ready" >&2
  cat "$LOG_DIR/query.log" >&2 || true
  exit 1
fi
if [[ -n "$QUERY_GRPC_ADDR" ]] && \
   ! grep -q "ReportStream gRPC ready" "$LOG_DIR/query.log"; then
  echo "error: query_gateway gRPC endpoint did not become ready" >&2
  cat "$LOG_DIR/query.log" >&2 || true
  exit 1
fi

if [[ "$BFF_ENABLED" == "1" ]]; then
  bff_ready=0
  for _ in $(seq 1 100); do
    if curl -fsS -o /dev/null -X POST "http://127.0.0.1:${BFF_PORT}/api/v1/auth/login" \
      -H 'content-type: application/json' \
      --data '{"username":"trader01","password":"lumin-trade","totp":"123456"}'; then
      bff_ready=1
      break
    fi
    sleep 0.1
  done
  if [[ "$bff_ready" != "1" ]]; then
    echo "error: trade-backend BFF did not become ready" >&2
    cat "$LOG_DIR/bff.log" >&2 || true
    exit 1
  fi
  echo "drive BFF parent REST + WS"
  if ! LUMIN_MVP_BFF_PORT="$BFF_PORT" LUMIN_MVP_BFF_DIR="$BFF_DIR" \
      node "$ROOT_DIR/scripts/parent_bff_smoke.mjs"; then
    echo "error: BFF parent REST/WS smoke failed" >&2
    cat "$LOG_DIR/bff.log" >&2 || true
    exit 1
  fi
fi

wait "$MARKET_PID"

sleep "${LUMIN_MVP_DRAIN_SECONDS:-1}"
cleanup
trap - EXIT INT TERM

if ! grep -Eq 'demo_orders=[1-9][0-9]*' "$LOG_DIR/trade.log"; then
  echo "error: no demo child order reached trade_gateway" >&2
  cat "$LOG_DIR/trade.log" >&2
  exit 1
fi
if ! grep -Eq 'demo_reports=([2-9]|[1-9][0-9]+)' "$LOG_DIR/trade.log"; then
  echo "error: no execution reports were emitted" >&2
  cat "$LOG_DIR/trade.log" >&2
  exit 1
fi
if ! grep -Eq 'fills=[1-9][0-9]*' "$LOG_DIR/query.log"; then
  echo "error: query_gateway did not receive fanout fills" >&2
  cat "$LOG_DIR/query.log" >&2
  exit 1
fi

cat <<MSG
MVP process smoke passed (Shared IPC, suffix=${SUFFIX}).
  market_data -> strategy_engine -> trade_gateway demo fill -> query_gateway
  ${QUERY_GRPC_ADDR:+query_gateway ReportStream -> optional gRPC endpoint ${QUERY_GRPC_ADDR}}
  ${BFF_SUMMARY}
Logs: ${LOG_DIR}
MSG
