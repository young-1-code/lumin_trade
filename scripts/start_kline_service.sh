#!/usr/bin/env bash
set -Eeuo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
APP_DIR="$ROOT_DIR/modules/kline_service"
CONFIG_FILE="${LUMIN_CONFIG_FILE:-$ROOT_DIR/config/kline_service.toml}"
PYTHON_BIN="${PYTHON_BIN:-python3}"

if ! command -v "$PYTHON_BIN" >/dev/null 2>&1; then
  echo "missing Python interpreter: $PYTHON_BIN" >&2
  exit 1
fi
if [[ ! -f "$APP_DIR/pyproject.toml" || ! -f "$CONFIG_FILE" ]]; then
  echo "kline service files are missing" >&2
  exit 1
fi
if ! "$PYTHON_BIN" - <<'PY'
import importlib.util
import sys

if sys.version_info < (3, 11):
    raise SystemExit("Python 3.11 or newer is required")
missing = [name for name in ("fastapi", "uvicorn", "duckdb", "pyarrow")
           if importlib.util.find_spec(name) is None]
if missing:
    raise SystemExit("missing Python packages: " + ", ".join(missing))
PY
then
  echo "install K-line dependencies with: $PYTHON_BIN -m pip install -e '$APP_DIR[test]'" >&2
  exit 1
fi

export PYTHONPATH="$APP_DIR${PYTHONPATH:+:$PYTHONPATH}"
cd "$ROOT_DIR"
echo "lumin-kline-service using $CONFIG_FILE"
exec "$PYTHON_BIN" -m kline_service.app --config "$CONFIG_FILE" "$@"
