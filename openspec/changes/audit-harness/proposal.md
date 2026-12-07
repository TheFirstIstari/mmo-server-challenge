# Change: audit-harness — tools + practices to keep the C server correct

## Why

A from-scratch C UDP server against a strict referee: one memory bug or
conformance drift = failed hold = score 0. Audit is a first-class work
stream, not a pre-submit scramble. (Also: winners are source-audited for
bot special-casing — single code path is itself an auditability rule.)

## Research: tools (dev-only; never in the submission folder)

| Layer | Tool | Use |
|---|---|---|
| Compile | `gcc -Wall -Wextra -Werror -fanalyzer`, clang `--analyze` | warnings + static paths |
| Lint | `cppcheck`, `clang-tidy` | bug patterns, lifetime/race checks |
| Memory | ASan + UBSan (all tests, bot runs) | OOB/UAF/UB; run under load, not just unit |
| Threads | TSan (tick+RX+fanout soak), helgrind spot-checks | races on rings/sessions/arenas |
| Fuzz | libFuzzer/AFL++ harnesses: frame parser, DATA parser, name validator, cookie verify | malformed-input crashes/hangs; seed with bot captures |
| Differential | movement + hotspot vectors vs reference math | f32/f64 exactness incl. `-ffp-contract=off` proof |
| Referee | `tide-bot --mode check` (gate), ramp/hold locally | protocol-level truth |
| Perf | `perf` + flamegraphs | confirm hotspots before optimizing |
| Review | Greptile on fork PRs (as in prior challenges) | second pair of eyes |

Environment: Ubuntu 24.04 container/VM for all audit runs (matches scoring
userspace/kernel 6.8; macOS lacks Valgrind-on-ARM and ships different
toolchains). Scoring-box-only items (`-march=native`, GSO paths) re-verified
on the AWS validation runs.

## Best practices (binding)

- Parse-first-validate: every byte from the network bounds-checked before
  use; malformed core frame → drop client (also the spec rule).
- No `malloc` on the tick path; arenas + fixed tables; assert budget.
- One code path for all clients (no human/bot branches anywhere).
- All shared tick↔thread handoffs via SPSC rings; sessions owned by one
  thread at a time (RX owns until handoff, tick owns sim state, fan-out
  reads shared-immutable per tick).
- Ship flags stay hardening-clean: `-O2+` keeps `_FORTIFY_SOURCE` and
  Ubuntu's default SSP; no `-fno-stack-protector`, no `strcpy`-class calls.
- Every fix gets a regression: unit, fuzz seed, or bot-run repro.

## Success criteria

- Zero ASan/UBSan/TSan findings across unit + fuzz + a 200-bot check run.
- Fuzz harnesses run ≥10 min clean each before M4.
- `perf` profile on file per M2 optimization claim.
