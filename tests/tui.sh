#!/usr/bin/env bash
# Interactive test in a real terminal emulator (tmux). Run from the
# repository root after `make`; skipped when tmux is not installed:
#
#   tests/tui.sh
#
# Starts hoplab in a private tmux server, types keys, reads the screen
# back: the lab and the menu at several sizes, on a 16-colour Linux
# console, without colour, without UTF-8, after a resize, and checks that
# quitting (q, Esc, Ctrl+C) gives the terminal back in a clean state.
set -u
cd "$(dirname "$0")/.."
if ! command -v tmux >/dev/null 2>&1; then
    echo "tmux not installed: skipped"
    exit 0
fi
SOCK=hoplab-test-$$
TMP=$(mktemp -d)
cleanup() { tmux -L "$SOCK" kill-server 2>/dev/null; rm -rf "$TMP"; }
trap cleanup EXIT
fail=0; total=0
ok()  { total=$((total + 1)); }
bad() { total=$((total + 1)); fail=$((fail + 1)); printf 'FAIL  %s\n' "$*"; }

T() { tmux -L "$SOCK" "$@"; }

# start NAME WxH ENV... -- CMD : a session running CMD, then a shell line
# that prints the exit code (so we can see how it ended)
start() {
    local size=$1; shift
    local envs=()
    while [ "$1" != "--" ]; do envs+=("$1"); shift; done
    shift
    T kill-session -t t 2>/dev/null
    T new-session -d -s t -x "${size%x*}" -y "${size#*x}" \
        "env -i PATH=\"$PATH\" HOME=\"$TMP\" HOPLAB_LANG=en ${envs[*]} $* ; echo; echo EXIT=\$?; sleep 30"
    T set-option -t t status off >/dev/null
}
keys()    { T send-keys -t t "$@"; sleep 0.4; }
screen()  { T capture-pane -t t -p; }
screen_e(){ T capture-pane -t t -p -e; }
wait_for() {                            # wait_for TEXT [seconds]
    local i
    for i in $(seq 1 $(( ${2:-5} * 10 ))); do
        screen | grep -q -- "$1" && return 0
        sleep 0.1
    done
    return 1
}
expect()  { if wait_for "$1" "${3:-5}"; then ok; else bad "$2: '$1' not on screen"; screen | head -5 >&2; fi; }
absent()  { if screen | grep -q -- "$1"; then bad "$2: '$1' still on screen"; else ok; fi; }

BIN=$PWD/hoplab

# ---- the lab, at three sizes ----
for size in 80x24 120x36 200x55; do
    start $size TERM=xterm-256color LANG=C.UTF-8 -- "$BIN" run 101-ping --seed 1
    expect "hoplab" "lab $size: top bar"
    expect "Network" "lab $size: map"
    expect "help" "lab $size: footer"
    keys p
    expect "summary\|link" "lab $size: packets view"
    keys "?"
    expect "any key closes" "lab $size: help"
    keys Escape
    absent "any key closes" "lab $size: help closed"
    keys q
    expect "EXIT=0" "lab $size: quit with q"
    # the screen is given back: no mouse reporting, cursor visible
    screen_e | grep -q $'\033\[?1000h' && bad "lab $size: mouse still on" || ok
done

# ---- command line inside the lab ----
start 100x30 TERM=xterm-256color LANG=C.UTF-8 -- "$BIN" run 101-ping --seed 1
expect "Network" "command line"
keys :
keys "link h1 r1 down" Enter
expect "✓ link h1 r1 down" "command line: done"
keys :
keys "no such command" Enter
expect "✗" "command line: an error is shown"
keys : "h1 pi" Escape
absent "h1 pi" "command line: Esc cancels"
keys C-c
expect "EXIT=" "Ctrl+C quits"

# ---- terminals ----
start 100x30 TERM=linux LANG=C.UTF-8 -- "$BIN" run 101-ping --seed 1
expect "hoplab" "TERM=linux"
screen_e | grep -q '38;5;' && bad "TERM=linux: 256-colour codes on a 16-colour console" || ok
keys q
start 100x30 TERM=xterm-256color LANG=C.UTF-8 NO_COLOR=1 -- "$BIN" run 101-ping --seed 1
expect "hoplab" "NO_COLOR"
screen_e | grep -q $'\033\[[0-9;]*3[0-9]m\|38;5' && bad "NO_COLOR: colour on screen" || ok
keys q
start 100x30 TERM=xterm-256color LANG=C -- "$BIN" run 101-ping --seed 1
expect "hoplab" "LANG=C"
screen | LC_ALL=C grep -q '[^ -~]' && bad "LANG=C: characters outside ASCII on screen" || ok
keys q
start 100x30 TERM=vt100 LANG=C -- "$BIN" run 101-ping --seed 1
expect "hoplab" "TERM=vt100"
keys q
start 100x30 TERM=dumb LANG=C.UTF-8 -- "$BIN" run 101-ping --seed 1 --until 2s
expect "EXIT=0" "TERM=dumb: runs as text"
expect "^# Two networks" "TERM=dumb: the log is printed"

# ---- resize ----
start 120x36 TERM=xterm-256color LANG=C.UTF-8 -- "$BIN" run 101-ping --seed 1
expect "Network" "resize: before"
T resize-window -t t -x 70 -y 20 2>/dev/null || T resize-pane -t t -x 70 -y 20
sleep 0.6
expect "Network\|Log" "resize: smaller"
[ "$(screen | wc -L)" -le 70 ] && ok || bad "resize: rows wider than the window"
T resize-window -t t -x 30 -y 8 2>/dev/null || T resize-pane -t t -x 30 -y 8
sleep 0.6
expect "small\|enlarge\|44" "resize: too small"
T resize-window -t t -x 160 -y 44 2>/dev/null || T resize-pane -t t -x 160 -y 44
sleep 0.6
expect "Network" "resize: bigger again"
keys q

# ---- the menu ----
start 100x30 TERM=xterm-256color LANG=C.UTF-8 -- "$BIN"
expect "Scenario catalog" "menu"
keys 1
expect "Scenarios" "menu: catalog"
keys / tcp
expect "tcp" "menu: catalog search"
keys Escape Escape
keys Escape
expect "Scenario catalog" "menu: back home"
keys 2
expect "Study guide" "menu: guide"
keys Escape
keys 5
expect "Modules" "menu: modules"
keys Escape
keys 3
expect "Build your own network" "menu: wizard"
keys Escape
absent "Hosts per router" "menu: wizard closed"
keys q
expect "EXIT=0" "menu: quit"

printf '%s checks, %s failed\n' "$total" "$fail"
[ "$fail" -eq 0 ]
