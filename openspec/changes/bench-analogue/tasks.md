# Tasks: bench-analogue

- [ ] Verify AVX-512 flags + `ethtool` on `enp5s0f*` (two-box option?)
- [ ] Ubuntu 24.04 bench container (toolchain, sysctl, governor + pin scripts)
- [ ] Loopback + `tc netem` profiles (baseline loss/reorder/dup)
- [ ] Pinning layout: server 4C/8T, bot disjoint; void-rate check
- [ ] Tidepool baseline (ramp + hold, fixed seeds, `bench-results/`)
- [ ] Ours vs Tidepool head-to-head (M2 exit gate)
- [ ] Harness script: run any `submissions/` entry unmodified in container
- [ ] ≥2 public entries compared (M4)
