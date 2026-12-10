#!/bin/bash
# Runs the server in the foreground. Binds UDP PORT..PORT+15.
set -euo pipefail
cd "$(dirname "$0")"
PORT="${PORT:-7000}"
HOTSPOT_SEED="${HOTSPOT_SEED:-1}"
ulimit -c 0
STATS=1 exec ./bin/abyss-server --port "$PORT" --seed "$HOTSPOT_SEED"
