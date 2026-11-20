#!/usr/bin/env bash

# Shared helpers for local component launchers.

if [[ -z "${LUMIN_ROOT_DIR:-}" ]]; then
  LUMIN_ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
fi
export LUMIN_ROOT_DIR

lumin_die() {
  echo "error: $*" >&2
  exit 1
}

lumin_require_command() {
  command -v "$1" >/dev/null 2>&1 || lumin_die "missing command: $1"
}

lumin_require_file() {
  [[ -f "$1" ]] || lumin_die "missing file: $1"
}

lumin_require_executable() {
  [[ -x "$1" ]] || lumin_die "missing executable: $1"
}

# Read a scalar TOML key from the simple, flat configuration files shipped in
# this repository.  The launchers intentionally do not depend on a TOML
# runtime; this helper only handles the key/value form used by those files.
lumin_toml_value() {
  local file="$1" key="$2"
  awk -v wanted="$key" '
    /^[[:space:]]*#/ || /^[[:space:]]*\[/ || NF == 0 { next }
    {
      line=$0
      sub(/[[:space:]]*#.*/, "", line)
      if (line ~ "^[[:space:]]*" wanted "[[:space:]]*=") {
        sub("^[[:space:]]*" wanted "[[:space:]]*=[[:space:]]*", "", line)
        gsub(/[[:space:]]+$/, "", line)
        print line
        exit
      }
    }
  ' "$file"
}

# Validate invariants shared by the independent core processes before any
# child is started.  A mismatched topic suffix creates a healthy-looking set
# of isolated processes that can never exchange messages, so fail early.
# Durable checks are opt-in because the checked-in configs also support local
# in-memory development.  Set LUMIN_CORE_REQUIRE_DURABLE=1 for production.
lumin_validate_core_configs() {
  local manager="$1" market="$2" strategy="$3" t0="$4" gateway="$5" query="$6"
  local expected_mode expected_suffix file mode suffix
  expected_mode="$(lumin_toml_value "$manager" mode | tr -d '"' | xargs)"
  expected_suffix="$(lumin_toml_value "$manager" topic_suffix | tr -d '"' | xargs)"
  [[ "$expected_mode" == "shared" ]] || lumin_die "trade-manager mode must be shared (got: ${expected_mode:-<empty>})"
  for file in "$market" "$strategy" "$t0" "$gateway" "$query"; do
    mode="$(lumin_toml_value "$file" mode | tr -d '"' | xargs)"
    [[ "$mode" == "$expected_mode" ]] || lumin_die "core config mode mismatch: $file has ${mode:-<empty>}, expected $expected_mode"
    suffix="$(lumin_toml_value "$file" topic_suffix | tr -d '"' | xargs)"
    [[ "$suffix" == "$expected_suffix" ]] || lumin_die "core topic_suffix mismatch: $file has '${suffix}', expected '${expected_suffix}'"
  done

  local manager_t0 gateway_t0
  manager_t0="$(lumin_toml_value "$manager" t0_enabled | tr -d '"' | xargs)"
  gateway_t0="$(lumin_toml_value "$gateway" t0_enabled | tr -d '"' | xargs)"
  if [[ "$manager_t0" == "true" || "$gateway_t0" == "true" ]]; then
    [[ "$manager_t0" == "true" && "$gateway_t0" == "true" ]] || \
      lumin_die "t0_enabled must be true in both trade-manager and trade-gateway configs"
  fi

  if [[ "${LUMIN_CORE_REQUIRE_DURABLE:-0}" == "1" ]]; then
    [[ "$(lumin_toml_value "$manager" storage_mode | tr -d '"' | xargs)" == "mysql" ]] || \
      lumin_die "durable core requires trade-manager storage_mode=mysql"
    [[ "$(lumin_toml_value "$manager" require_persistent_storage | tr -d '"' | xargs)" == "true" ]] || \
      lumin_die "durable core requires trade-manager require_persistent_storage=true"
    [[ "$(lumin_toml_value "$strategy" memory_state | tr -d '"' | xargs)" == "false" ]] || \
      lumin_die "durable core requires strategy-engine memory_state=false"
    [[ "$(lumin_toml_value "$gateway" memory_state | tr -d '"' | xargs)" == "false" ]] || \
      lumin_die "durable core requires trade-gateway memory_state=false"
  fi
}

lumin_setup_shared_memory_prefix() {
  if [[ -z "${LUMIN_SHARED_MEMORY_PREFIX:-}" ]]; then
    if [[ "$(uname -s)" == "Linux" && -d /dev/shm && -w /dev/shm ]]; then
      LUMIN_SHARED_MEMORY_PREFIX=/dev/shm/btchanel
    else
      LUMIN_SHARED_MEMORY_PREFIX="${TMPDIR:-/tmp}/lumin_trade_shared"
    fi
  fi
  [[ "$LUMIN_SHARED_MEMORY_PREFIX" = /* ]] || \
    lumin_die "LUMIN_SHARED_MEMORY_PREFIX must be an absolute path: $LUMIN_SHARED_MEMORY_PREFIX"
  mkdir -p "$LUMIN_SHARED_MEMORY_PREFIX"
  [[ -d "$LUMIN_SHARED_MEMORY_PREFIX" && -w "$LUMIN_SHARED_MEMORY_PREFIX" ]] || \
    lumin_die "shared-memory prefix is not writable: $LUMIN_SHARED_MEMORY_PREFIX"
  export LUMIN_SHARED_MEMORY_PREFIX
}

lumin_cmake_build() {
  local source_dir="$1"
  local build_dir="$2"
  shift 2
  lumin_require_command cmake
  if [[ -f "$build_dir/CMakeCache.txt" ]]; then
    local cached_source
    cached_source="$(sed -n 's#^CMAKE_HOME_DIRECTORY:INTERNAL=##p' "$build_dir/CMakeCache.txt" | head -n 1)"
    if [[ -n "$cached_source" && "$cached_source" != "$source_dir" ]]; then
      echo "reinitializing stale CMake build directory: $build_dir"
      rm -rf "$build_dir"
    fi
  fi
  cmake -S "$source_dir" -B "$build_dir" "$@"
  cmake --build "$build_dir" -j"${LUMIN_BUILD_JOBS:-2}"
}
