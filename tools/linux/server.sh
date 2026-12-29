#!/usr/bin/env bash
# Build the opentruck game server on the Linux host and restart it under pd (process "opentruck-server").
#   tools/linux/server.sh build      fetch third_party (shared/tools/linux/fetch_deps.sh), configure (first time) + build into build/server
#   tools/linux/server.sh restart    build, then `pd restart opentruck-server` (pd = the process daemon on my server)
# First start (once): see tools/linux/run_server.sh. cmake: PATH, or ~/.local/bin/cmake (Kitware tarball, no sudo).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
BUILD="$ROOT/build/server"
CMAKE="$(command -v cmake || echo "$HOME/.local/bin/cmake")"

build() {
    [ -f "$ROOT/shared/otp.h" ] || { echo "shared/ is empty, run: git submodule update --init" >&2; exit 1; }
    bash "$ROOT/shared/tools/linux/fetch_deps.sh"
    [ -f "$BUILD/CMakeCache.txt" ] || "$CMAKE" -S "$ROOT" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release
    "$CMAKE" --build "$BUILD" -j"$(nproc)"
}

case "${1:-}" in
build) build ;;
restart) build && pd restart opentruck-server ;;
*) sed -n '2,4p' "$0"; exit 2 ;;
esac
