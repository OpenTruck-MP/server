#!/usr/bin/env bash
# My server's entry point under pd (its process daemon):
#   pd start --name opentruck-server --cwd ~/server/build/server --script ../../tools/linux/run_server.sh \
#            --interpreter bash --restart        (pd resolves --script relative to --cwd)
# Runtime data (layouts/, plugins/, admin_token.txt, companies.txt, server_cmd.txt) is next to the exe. Logs: pd logs.
cd "$(dirname "$0")/../../build/server"
exec ./opentruck_server --bind 0.0.0.0 --http 0.0.0.0:42880 --traffic shared "$@"
