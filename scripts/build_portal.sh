#!/usr/bin/env bash
set -Eeuo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/lib/common.sh"

if [[ "${1:-}" == "--help" || "${1:-}" == "-h" ]]; then
  cat <<'MSG'
usage: scripts/build_portal.sh
Builds both frontend dist directories used by the single-port BFF mode.
MSG
  exit 0
fi

lumin_require_command npm

build_frontend() {
  local name="$1"
  local app_dir="$2"
  lumin_require_file "$app_dir/package.json"
  echo "building $name"
  cd "$app_dir"
  if [[ -f package-lock.json || -f npm-shrinkwrap.json ]]; then
    npm ci
  elif [[ -x node_modules/.bin/tsc && -x node_modules/.bin/vite ]]; then
    # Some checkouts are prepared with pnpm but intentionally do not commit a
    # lockfile for this small frontend. Re-running npm install against pnpm's
    # virtual store can make npm's Arborist fail; usable dependencies are
    # already enough for the build, so keep the existing installation.
    echo "using existing $name dependencies (no lockfile)"
  else
    echo "warning: $name has no npm lockfile; using npm install" >&2
    npm install
  fi
  npm run build
}

build_frontend trade-web "$LUMIN_ROOT_DIR/modules/portal/frontend/trade-web"
build_frontend admin-web "$LUMIN_ROOT_DIR/modules/portal/frontend/admin-web"

echo "portal frontend builds ready for single-port BFF deployment"
