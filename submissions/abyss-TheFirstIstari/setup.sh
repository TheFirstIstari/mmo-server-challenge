#!/bin/bash
# Extra sysctl tuning; runs as root after ops/tune-linux.sh.
# Raise socket buffer ceilings/defaults (128/16 MiB), backlog, UDP memory,
# NAPI budget, bypass conntrack on the UDP game ports, and widen NIC rings.
# NOTE: Preserve AWS ENA's default multi-queue `mq` qdisc (never replace root with single-queue fq!).
set -euo pipefail
sysctl -w \
  net.core.rmem_max=134217728 \
  net.core.wmem_max=134217728 \
  net.core.rmem_default=16777216 \
  net.core.wmem_default=16777216 \
  net.core.optmem_max=262144 \
  net.core.netdev_max_backlog=250000 \
  net.core.netdev_budget=600 \
  net.core.netdev_budget_usecs=8000 \
  net.core.dev_weight=128 \
  net.ipv4.udp_mem="524288 1048576 2097152" \
  >/dev/null 2>&1 || true

PORT="${PORT:-7000}"
END=$((PORT + 15))
if command -v iptables >/dev/null 2>&1; then
  iptables -t raw -C PREROUTING -p udp --dport "$PORT:$END" -j NOTRACK 2>/dev/null \
    || iptables -t raw -A PREROUTING -p udp --dport "$PORT:$END" -j NOTRACK 2>/dev/null || true
  iptables -t raw -C OUTPUT -p udp --sport "$PORT:$END" -j NOTRACK 2>/dev/null \
    || iptables -t raw -A OUTPUT -p udp --sport "$PORT:$END" -j NOTRACK 2>/dev/null || true
fi

IFACE="$(ip -o route show default 2>/dev/null | awk '{print $5; exit}' || true)"
if [ -n "${IFACE:-}" ] && command -v ethtool >/dev/null 2>&1; then
  ethtool -G "$IFACE" rx 4096 tx 1024 2>/dev/null || true # Tx max is 1K; 4096 fails the whole command
  ethtool -C "$IFACE" adaptive-rx on tx-usecs 128 2>/dev/null || true # batch TX completions; +64us latency
fi
# THP compaction stalls show up as 100ms+ tail ticks; arena already opts out via
# MADV_NOHUGEPAGE, this covers glibc/kernel/ENA mappings too.
echo never > /sys/kernel/mm/transparent_hugepage/enabled 2>/dev/null || true
echo never > /sys/kernel/mm/transparent_hugepage/defrag 2>/dev/null || true
# XPS + IRQ affinity: pin each ENA TX queue and its completion IRQ to one vCPU
# so alloc (sendmmsg) and free (NAPI) happen on the same core. Best-effort.
if [ -n "${IFACE:-}" ]; then
  i=0; ncpu=$(nproc 2>/dev/null || echo 8)
  for q in /sys/class/net/"$IFACE"/queues/tx-*; do
    [ -d "$q" ] || continue
    printf '%x' $((1 << (i % ncpu))) > "$q/xps_cpus" 2>/dev/null || true
    i=$((i + 1))
  done
fi
# ENA IRQ affinity: round-robin the interface's interrupt vectors over all
# vCPUs so RX softirq/NAPI work spreads with the queues (best-effort).
if [ -n "${IFACE:-}" ]; then
  i=0; ncpu=$(nproc 2>/dev/null || echo 8)
  for d in /proc/irq/[0-9]*; do
    if grep -qs "$IFACE" "$d/actions" 2>/dev/null; then
      printf '%x' $((1 << (i % ncpu))) > "$d/smp_affinity" 2>/dev/null || true
      i=$((i + 1))
    fi
  done
fi
