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
