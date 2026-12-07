# GOLDRUSH — MMO Server Challenge entry

## Purpose

Beat Tidepool's 13,000-player hold on one AWS `c6in.2xlarge`, reach the
fun-round top 5, and contend for Best MMO too. Stack: **C (gnu11)**,
epoll + `sendmmsg`/`recvmmsg` + UDP GSO, pthreads, single `gcc` build.

## Constraints (non-negotiable)

- Frozen v1 core contract: `openspec/specs/core-conformance/spec.md`
  (distilled from `vendor:docs/CORE.md` + `docs/PROTOCOL.md`).
- One box, normal kernel networking (no AF_XDP/DPDK/raw/GSO-excepted eBPF).
- Same build + config for benchmark and fun round. No benchmark mode.
- No special-casing bots: one code path for every client, human or bot.
- Submission PR touches only `submissions/goldrush-TheFirstIstari/`.
- MIT license. Deadline: December 26, 2026.

## Key references (vendor checkout, for porting — never linked)

- `crates/common/src/core.rs` — hotspot path, `step_terrain`, movement math.
- `crates/common/src/rng.rs` — splitmix64 (hotspot seed stream).
- `crates/common/src/udp.rs` — datagram wire format + client semantics.
- `crates/common/src/proto.rs` — opcodes, frame layouts, STATE_RECORD=13.
- `crates/bot/` — the referee; `tide-bot --mode check` is the gate.
- `crates/bridge/` — fun-round WebSocket proxy; client target.
- `entry/` — working install/build/run/setup scripts to crib.
- `ops/tune-linux.sh` — runs before our `setup.sh`.

## Workflow

- `spec/openspec` — this spec (never in the submission PR).
- `submission/goldrush-TheFirstIstari` — branched from `vendor/main`,
  contains only the submission folder. PR opened early, updated to deadline.
- Issues + milestones on the fork (`TheFirstIstari/mmo-server-challenge`).
- `vendor` remote tracks `arjaythedev/mmo-server-challenge` (rules frozen;
  pull rarely, rebase submission branch if needed).
