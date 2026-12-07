#!/bin/bash
# Runs once as root on clean Ubuntu 24.04: toolchain only.
set -euo pipefail
apt-get update && apt-get install -y build-essential
