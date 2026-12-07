# Tasks: audit-harness

- [ ] Ubuntu 24.04 dev container (gcc, clang, cppcheck, valgrind, AFL++)
- [ ] Warning-clean baseline: `-Wall -Wextra -Werror -fanalyzer`
- [ ] ASan+UBSan build target; run unit tests + 200-bot check under it
- [ ] TSan build target; soak tick+RX+fanout; zero races
- [ ] Fuzz harnesses: frames, DATA datagrams, names, cookies (≥10 min clean)
- [ ] Differential vectors: movement (f32 edge cases) + hotspot path
- [ ] Fork CI: build + unit + check-mode conformance on every push
- [ ] Greptile (or equivalent) review on the submission PR pre-deadline
- [ ] Loss/reorder/dup injection (1% loss): `--mode check` stays green
- [ ] Slow-client kill test (backlog cap) + handshake abuse tests
- [ ] Under-load sanitizer runs (2k+ bots, not just unit tests)
