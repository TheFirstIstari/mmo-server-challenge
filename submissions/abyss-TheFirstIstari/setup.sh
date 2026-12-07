#!/bin/bash
# Extra sysctl tuning; runs as root after ops/tune-linux.sh.
set -euo pipefail
sysctl -w net.core.rmem_max=134217728 net.core.wmem_max=134217728
sysctl -w net.core.netdev_max_backlog=8192
