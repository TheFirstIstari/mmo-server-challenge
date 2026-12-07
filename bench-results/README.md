# Head-to-head, 2026-12-07 (rig: cachyos-x8664)

Same procedure for every entry: seed `HOTSPOT_SEED=1001`, `--bot-seed 7`,
official ramp (`--start 1000 --step 1000 --step-secs 60`) then 5-min holds,
stepping down 1000 until a hold passes. Server pinned to CPUs 0-3,16-19
(4 cores/8 threads), bot to 4-15,20-31 (`--threads 24`), `ulimit -n 1000000`.
Each entry ran unmodified via its own `run.sh` (Tidepool: reference binary,
default threads, `data/tidepool_terrain.txt` + matching `--terrain` for bots;
all others open map). Runs with box-contamination (CI bursts, same-user
GitHub runner) were discarded as void; later runs deprioritized CI batch
procs (`renice +15`, same-user, reversible) and carried a load monitor.

## Scores (highest passing 5-min hold)

| Entry | Score | Hold p95/p99 (ms) | Bytes/player/s | Ramp best |
|---|---|---|---|---|
| Starfall Meadow (PR #5) | **12,000** | 7 / 9 | 38,021 | 12,000 (13k step void: CI) |
| ABYSS (ours, pre-optimization) | **11,000** | 20 / 25 | 35,655 | 13,000 |
| Tidepool (reference) | **11,000** | 27 / 31 | 59,133 | 13,000 |
| Starfall Arena (PR #4) | **8,000** | 8 / 10 | 24,466 | 8,000 |
| Hell Casino (PR #3) | **6,000** | 10 / 15 | 19,401 | 8,000 |

Tie-breaks at 11k favor us over Tidepool (p99 25 vs 31, bytes 35.7k vs 59.1k).
Our 12k hold fails marginally (p95 81 / p99 549 vs limits 50/100); server fan
averages ~33ms but clustered patches run ~52ms/tick and lateness accumulates.
Meadow is the team to beat: 12k with deep headroom (p99 9ms).

Raw `.out`/`.json` per run in this directory (server logs stay on the rig).

## Environment (differs from official c6in.2xlarge — relative ranks only)

- AMD Ryzen 9 9955HX (Zen 5, 16C/32T), 29 GB, CachyOS kernel 7.3.5-arch1-1
- gcc 16.2.1, Rust 1.100.0, `-march=native` = znver5 (official: icelake-server)
- governor `powersave` (no sudo to set `performance`), boost to ~5.4 GHz
- same-box loopback (no NIC ceiling, no ENA drops); `rmem/wmem_max` 4 MB
- steady background: beam.smp ~35% of one core, cadvisor ~3% (in all runs)
- Tidepool holds 13k officially but 11k here: this box is the harsher side.
