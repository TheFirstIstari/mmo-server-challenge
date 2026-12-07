#!/bin/bash
# Eligibility guard: run often. Fails on any submission-rule drift.
# Usage: ./check-eligible.sh [worktree]  (default: ../mmo-abyss)
set -u
W="${1:-../mmo-abyss}"
case "$W" in /*) ;; *) W="$(pwd)/$W";; esac
E="$W/submissions/abyss-TheFirstIstari"
fail=0
no() { echo "FAIL: $*"; fail=1; }
ok() { echo "ok: $*"; }

if git -C "$W" diff --name-only vendor/main...HEAD 2>/dev/null | grep -v '^submissions/abyss-TheFirstIstari/' | grep -q .; then
  no "branch touches files outside submissions/abyss-TheFirstIstari/"
  git -C "$W" diff --name-only vendor/main...HEAD | grep -v '^submissions/abyss-TheFirstIstari/' | head
else ok "branch touches only our folder"; fi
# 2. required files
for f in install.sh build.sh run.sh web/index.html README.md; do
  [ -f "$E/$f" ] && ok "$f exists" || no "$f missing"
done
# 3. scripts executable
for f in install.sh build.sh run.sh setup.sh; do
  [ -x "$E/$f" ] && ok "$f executable" || no "$f not executable"
done
# 4. no binaries / build output committed
if git -C "$W" ls-files 'submissions/abyss-TheFirstIstari/*' | grep -Eq 'bin/|build/|\.o$|\.a$|target/|node_modules/'; then
  no "build output committed"
else ok "no build output committed"; fi
# 5. self-contained: no references outside the folder
if grep -rn --include='*.sh' --include='*.c' --include='*.h' -E '\.\./\.\./(crates|data)' "$E" 2>/dev/null | grep -q .; then
  no "references shared crates/ or data/"
else ok "self-contained (no ../../crates|data refs)"; fi
# 6. one human/bot code path: no bot special-casing markers
if grep -rniE 'bot[_ ]?(traffic|check|detect)|is_?bot|special[_ -]?case' "$E/src" 2>/dev/null | grep -q .; then
  no "suspicious bot special-casing markers"
else ok "no bot special-casing markers"; fi
# 7. no banned networking
if grep -rnE 'AF_XDP|XDP|DPDK|PACKET_|SOCK_RAW|AF_PACKET' "$E/src" 2>/dev/null | grep -q .; then
  no "banned kernel-bypass API"
else ok "no kernel-bypass API"; fi
# 8. ports: run.sh must honor PORT (binds PORT..PORT+15 at runtime; static check)
grep -q 'PORT' "$E/run.sh" && ok "run.sh honors PORT" || no "run.sh ignores PORT"
exit $fail
