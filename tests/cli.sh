#!/usr/bin/env bash
# Command-line test. Run from the repository root after `make`:
#
#   tests/cli.sh
#
# Every command, its exit code, what goes to stdout and stderr, colour on
# and off, wrong input of every kind. Nothing here needs a terminal.
set -u
cd "$(dirname "$0")/.."
BIN=$PWD/hoplab
TMP=$(mktemp -d); trap 'rm -rf "$TMP"' EXIT
export HOPLAB_LANG=en LANG=C.UTF-8 TERM=xterm-256color
unset NO_COLOR HOPLAB_COLOR HOPLAB_ASCII
fail=0; total=0
ESC=$(printf '\033')

ok()  { total=$((total + 1)); }
bad() { total=$((total + 1)); fail=$((fail + 1)); printf 'FAIL  %s\n' "$*"; }

# run CMD...: sets $rc, $out (stdout) and $err (stderr)
run() {
    "$BIN" "$@" >"$TMP/out" 2>"$TMP/err"
    rc=$?
    out=$(cat "$TMP/out")
    err=$(cat "$TMP/err")
}
expect_rc()   { if [ "$rc" -eq "$1" ]; then ok; else bad "$2: exit $rc, expected $1 (stderr: ${err:0:120})"; fi; }
expect_out()  { if grep -q -- "$1" "$TMP/out"; then ok; else bad "$2: '$1' not in stdout"; fi; }
expect_err()  { if grep -q -- "$1" "$TMP/err"; then ok; else bad "$2: '$1' not in stderr"; fi; }
no_out()      { if grep -q -- "$1" "$TMP/out"; then bad "$2: '$1' in stdout"; else ok; fi; }
no_escapes()  { if grep -q "$ESC" "$TMP/out" "$TMP/err"; then bad "$1: escape codes in piped output"; else ok; fi; }
has_escapes() { if grep -q "$ESC" "$TMP/out"; then ok; else bad "$1: no colour with --color always"; fi; }

# ---- version and help ----
for v in version --version -V; do
    run $v
    expect_rc 0 "$v"
    [ "$out" = "hoplab 1.0.0" ] && ok || bad "$v printed '$out'"
done
for h in help --help -h; do
    run $h
    expect_rc 0 "$h"
    expect_out "Usage:" "$h"
    expect_out "snapshot" "$h"
    expect_out "--color" "$h"
    no_escapes "$h"
done
run help --color always
has_escapes "help --color always"
expect_out "Usage:" "help --color always"
run                                     # no command, not a terminal: the help
expect_rc 0 "no arguments"
expect_out "Usage:" "no arguments"
run help ping
expect_rc 0 "help ping"
expect_out "ping" "help ping"
run help no-such-module
expect_rc 1 "help no-such-module"
expect_err "unknown module" "help no-such-module"

# ---- wrong input ----
run frobnicate
expect_rc 2 "unknown command"
expect_err "unknown command 'frobnicate'" "unknown command"
expect_err "Usage:" "unknown command"
[ -z "$out" ] && ok || bad "unknown command wrote to stdout"
run list --bogus
expect_rc 2 "unknown option"
expect_err "'--bogus'" "unknown option"
run run 101-ping --seed
expect_rc 2 "option without its value"
expect_err "'--seed'" "option without its value"
run list --color banana
expect_rc 2 "--color banana"
expect_err "auto, always, never" "--color banana"
run run
expect_rc 2 "run without a scenario"
expect_err "which scenario" "run without a scenario"
run run no-such-lab
expect_rc 2 "run no-such-lab"
expect_err "scenario not found" "run no-such-lab"
run run 101-ping --until soon
expect_rc 2 "--until soon"
expect_err "bad time" "--until soon"
run node 101-ping
expect_rc 2 "node without nodes"
run node 101-ping zz9 --headless
expect_rc 2 "node with an unknown node"
expect_err "unknown node 'zz9'" "node with an unknown node"
run windows
expect_rc 2 "windows without a scenario"
run plan
expect_rc 2 "plan without a scenario"
run run 101-ping --color=never --quiet --seed 1 --lang en
expect_rc 0 "--color=never form"

# ---- list and modules ----
run list
expect_rc 0 "list"
expect_out "101-ping" "list"
expect_out "Foundations" "list"
no_escapes "list"
run list --color always
has_escapes "list --color always"
run list --names
expect_rc 0 "list --names"
n=$(ls scenarios/*.nl | wc -l)
[ "$(wc -l <"$TMP/out")" -eq "$n" ] && ok || bad "list --names: $(wc -l <"$TMP/out") lines for $n scenarios"
grep -qv '^[0-9a-z-]*$' "$TMP/out" && bad "list --names: not just names" || ok
run modules
expect_rc 0 "modules"
expect_out "ping" "modules"
expect_out "Queue disciplines" "modules"
no_escapes "modules"
run modules --names
expect_rc 0 "modules --names"
grep -qx "tcp" "$TMP/out" && ok || bad "modules --names: no tcp"
grep -q " " "$TMP/out" && bad "modules --names: not just names" || ok
HOPLAB_HOME=$TMP/empty "$BIN" list >/dev/null 2>"$TMP/err"; rc=$?
expect_rc 1 "list with no catalog"
expect_err "no scenarios found" "list with no catalog"

# ---- headless runs ----
run run 101-ping --quiet --seed 1
expect_rc 0 "run --quiet"
[ "$(tail -1 "$TMP/out")" = "PASS  Two networks and a router: ping, traceroute, fragmentation" ] && ok ||
    bad "run --quiet: last line '$(tail -1 "$TMP/out")'"
[ "$(wc -l <"$TMP/out")" -eq 1 ] && ok || bad "run --quiet printed more than the verdict"
no_escapes "run --quiet"
run run 101-ping --headless --seed 1
expect_rc 0 "run --headless"
expect_out "^# Two networks" "run --headless"
expect_out "^  ok    " "run --headless"
expect_out " ms  h1       L" "run --headless"
no_escapes "run --headless"
cp "$TMP/out" "$TMP/plain"
run run 101-ping --headless --seed 1 --color always
has_escapes "run --headless --color always"
# the same text once the colour is taken away
sed "s/$ESC\[[0-9;]*m//g" "$TMP/out" >"$TMP/stripped"
cmp -s "$TMP/plain" "$TMP/stripped" && ok || bad "coloured headless output differs from the plain one: $(diff "$TMP/plain" "$TMP/stripped" | head -3)"
run run 101-ping --headless --seed 1 --detail 3
[ "$(wc -l <"$TMP/out")" -gt "$(wc -l <"$TMP/plain")" ] && ok || bad "--detail 3 is not more detailed"
# same seed, same run
"$BIN" run 220-tcp-loss --headless --seed 7 >"$TMP/a" 2>&1
"$BIN" run 220-tcp-loss --headless --seed 7 >"$TMP/b" 2>&1
cmp -s "$TMP/a" "$TMP/b" && ok || bad "same seed, different runs"
TERM=dumb "$BIN" run 101-ping --seed 1 --quiet >"$TMP/out" 2>&1; rc=$?
expect_rc 0 "TERM=dumb run"

# a lab whose expectations fail, and one that does not load
cat >"$TMP/fails.nl" <<'EOF'
title A lab that fails on purpose
node h1 host
node h2 host
link h1 h2
auto all
run h1 ping h2 count=1
expect h1 ping.reply >= 5
expect h1 ping.sent >= 1
duration 3s
EOF
cat >"$TMP/broken.nl" <<'EOF'
title Broken
node h1 host
link h1 nowhere
EOF
run run "$TMP/fails.nl" --quiet --seed 1
expect_rc 1 "failing lab"
expect_out "^  FAIL  h1 ping.reply >= 5" "failing lab: the failed expectation"
no_out "ping.sent" "failing lab: --quiet shows only failures"
expect_out "^FAIL  A lab that fails" "failing lab: verdict"
run run "$TMP/broken.nl" --quiet
expect_rc 2 "broken lab"

# ---- check ----
run check 101-ping 100-two-hosts
expect_rc 0 "check two labs"
expect_out "2 scenarios, 0 failed" "check two labs"
expect_out "^PASS  Two hosts" "check two labs"
no_escapes "check"
run check no-such-lab
expect_rc 2 "check no-such-lab"
run check 101-ping "$TMP/fails.nl" "$TMP/broken.nl" --jobs 3
expect_rc 1 "check with failures"
expect_out "3 scenarios, 2 failed" "check with failures"
expect_out "FAIL  A lab that fails" "check with failures"
expect_out "broken.nl (error or crash)" "check with failures"
expect_out "  FAIL  h1 ping.reply" "check with failures: the expectation"
# the order and the text do not depend on the number of jobs
"$BIN" check 100-two-hosts 101-ping 102-link-properties 120-tcp-handshake --jobs 1 >"$TMP/j1" 2>&1
"$BIN" check 100-two-hosts 101-ping 102-link-properties 120-tcp-handshake --jobs 8 >"$TMP/j8" 2>&1
cmp -s "$TMP/j1" "$TMP/j8" && ok || bad "check --jobs 1 and --jobs 8 differ"
run check 101-ping --color always
has_escapes "check --color always"
expect_out "passed" "check --color always"

# ---- plan ----
run plan 101-ping
expect_rc 0 "plan"
expect_out "hoplab node" "plan"
expect_out "hoplab monitor" "plan"

# ---- guide ----
run guide
expect_rc 0 "guide (piped)"
expect_out "Foundations" "guide (piped)"
no_escapes "guide"
run guide tcp
expect_rc 0 "guide tcp"
expect_out "^# " "guide tcp"
run guide TCP
expect_rc 0 "guide TCP (any case)"
run guide no-such-topic
expect_rc 1 "guide no-such-topic"
expect_err "no guide topic matches" "guide no-such-topic"

# ---- snapshot ----
run snapshot
expect_rc 0 "snapshot"
[ "$(wc -l <"$TMP/out")" -eq 36 ] && ok || bad "snapshot: $(wc -l <"$TMP/out") rows, expected 36"
expect_out "Scenario catalog" "snapshot"
no_escapes "snapshot"
for s in menu catalog guide modules wizard demos open; do
    run snapshot $s --size 80x24 --check
    expect_rc 0 "snapshot $s"
    [ "$(wc -l <"$TMP/out")" -eq 24 ] && ok || bad "snapshot $s: not 24 rows"
    [ "$(wc -L <"$TMP/out")" -le 80 ] && ok || bad "snapshot $s: wider than 80"
done
run snapshot 101-ping --at 2s --keys "p" --size 100x30 --seed 1
expect_rc 0 "snapshot of a lab"
expect_out "Packets" "snapshot of a lab"
expect_out "ICMP" "snapshot of a lab"
run snapshot 101-ping --at 2s --keys "?" --size 100x30 --seed 1
expect_out "any key closes this help" "snapshot help overlay"
run snapshot 101-ping --at 2s --keys "click:5,2" --size 100x30 --seed 1
expect_rc 0 "snapshot with a click"
run snapshot 101-ping --ansi --size 80x24
has_escapes "snapshot --ansi"
run snapshot catalog tcp --size 100x30
expect_out "TCP" "snapshot catalog search"
no_out "Static routing" "snapshot catalog search"
run snapshot guide routing --size 100x30
expect_rc 0 "snapshot guide topic"
run snapshot no-such-screen
expect_rc 2 "snapshot no-such-screen"
for sz in 5x5 abc 80 80x 0x0 99999x99999; do
    run snapshot menu --size "$sz"
    expect_rc 2 "snapshot --size $sz"
done
run snapshot 101-ping --at never
expect_rc 2 "snapshot --at never"
LANG=C "$BIN" snapshot menu --size 80x24 >"$TMP/out" 2>&1
LC_ALL=C grep -q '[^ -~]' "$TMP/out" && bad "LANG=C snapshot is not plain ASCII" || ok
HOPLAB_ASCII=1 "$BIN" snapshot 101-ping --size 80x24 >"$TMP/out" 2>&1
LC_ALL=C grep -q '[^ -~]' "$TMP/out" && bad "HOPLAB_ASCII=1 snapshot is not plain ASCII" || ok
# the same frame twice
"$BIN" snapshot 232-ospf-costs --at 20s --seed 3 --keys "Tab Right" >"$TMP/a" 2>&1
"$BIN" snapshot 232-ospf-costs --at 20s --seed 3 --keys "Tab Right" >"$TMP/b" 2>&1
cmp -s "$TMP/a" "$TMP/b" && ok || bad "snapshot is not reproducible"

# ---- languages ----
HOPLAB_LANG=it "$BIN" help >"$TMP/out" 2>&1
grep -q "Uso:" "$TMP/out" && ok || bad "help in Italian"
"$BIN" help --lang it >"$TMP/out" 2>&1
grep -q "Uso:" "$TMP/out" && ok || bad "help --lang it"
HOPLAB_LANG=it "$BIN" snapshot menu --size 100x30 >"$TMP/out" 2>&1
grep -q "Catalogo" "$TMP/out" && ok || bad "menu in Italian"

printf '%s checks, %s failed\n' "$total" "$fail"
[ "$fail" -eq 0 ]
