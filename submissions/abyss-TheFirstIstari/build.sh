#!/bin/bash
# Builds the server as a normal user. web/ is static (no bundle step).
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p bin
cc -std=gnu11 -D_GNU_SOURCE -O3 -march=native -flto -ffp-contract=off -Wall -Wextra -Werror \
  -o bin/abyss-server src/main.c src/proto.c src/util.c src/udp.c src/sim.c src/fanout.c src/game.c src/net.c src/terrain.c src/tx.c -pthread -lm
