# Change: bench-analogue — cachyos-x8664 as the comparison rig

## Why

AWS validation runs cost money and wall-clock; iteration needs a same-day
rig. The owned `cachyos-x8664` box becomes the analogue: not for absolute
scores (hardware differs), but for relative comparison — ours vs Tidepool
vs any public `submissions/` entry, plus profiling and regression gates.

## Hardware (probed 2026-12-07, `powerpc@cachyos-x8664` via Tailscale)

- CPU: AMD Ryzen 9 9955HX, 16C/32T, Zen 5, AVX-512 (f/cd/bw/dq/vl/vbmi/ifma
  confirmed) — the `-march=native`/AVX512 path is testable here.
- RAM: 29 GB. Kernel 7.3.5-arch (CachyOS). Docker 29 present.
- NICs: `enp4s0` 1 GbE (too slow for cross-box loads); `enp5s0f0np0/f1np1`
  10G-capable but unlinked (needs peer + sudo; two-box option later).

## Parity plan (official = c6in.2xlarge, 8 vCPU Ice Lake, 16 GB, 12.5 GbE)

- Ubuntu 24.04 container for builds + runs (glibc 2.39 / gcc 13 parity).
- Server pinned to 4 physical cores / 8 threads (mimics 8 vCPUs);
  `tide-bot` on a disjoint 8–16 threads; verify zero load-gen voids.
- Same-box loopback (no NIC ceiling) + `tc netem` loss/reorder/dup to
  match the official ~2e-6 loss reality (see audit-harness).
- `performance` governor during runs; `tune-linux.sh`-equivalent sysctl
  on the host; per-run environment log (governor, pins, seeds).
- Build flags: `-march=native` means znver5 here vs icelake-server
  there — always A/B against pinned `-march=x86-64-v4` before trusting
  a delta.

## Known deltas (log with every result)

Zen 5 vs Ice Lake IPC/SMT; kernel 7.3 vs 6.8 (io_uring features differ —
  provided buffers work here, rejected there); CachyOS scheduler vs
  generic; loopback vs ENA (no drops/coalescing unless netem adds them);
  same-box contention (mitigated by pinning, verified by solo reruns).

## Methodology

Fixed `HOTSPOT_SEED` + `--bot-seed` per comparison round; same ramp+hold
procedure per entry; metrics = max hold, tick p99, bytes/player/s, plus
`perf` capture. Any public submission runs unmodified in the container
via its own install/build/run.sh. Results summaries committed under
`bench-results/` (raws gitignored).

## Success criteria

- Tidepool baseline reproduced relatively (rank + profile shape sane).
- Ours vs Tidepool head-to-head on identical seeds before M2 exit.
- ≥2 public entries compared before M4.
