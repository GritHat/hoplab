#!/usr/bin/env bash
# Layout test. Run from the repository root after `make`:
#
#   tests/layout.sh            every lab, every view, three sizes
#   tests/layout.sh quick      every lab at 100x30, a few views
#
# Each screen is drawn off-screen with `hoplab snapshot --check`, which
# fails when anything was drawn over the border of a panel (text that
# runs out of its box, a panel that overlaps another). Also checked:
# every row of the frame is exactly as wide as the screen, the menu
# screens at every size, and the smallest sizes (the "window too small"
# notice instead of a broken layout).
set -u
cd "$(dirname "$0")/.."
BIN=./hoplab
QUICK=${1:-}
JOBS=$(nproc 2>/dev/null || echo 4)
TMP=$(mktemp -d); trap 'rm -rf "$TMP"' EXIT
export HOPLAB_LANG=${HOPLAB_TEST_LANG:-en} LANG=C.UTF-8 TERM=xterm-256color

if [ "$QUICK" = quick ]; then
    SIZES="100x30"
    VIEWS=("" "p" "p Up Enter" "s" "?")
else
    SIZES="80x24 100x30 160x44"
    VIEWS=("" "p" "p Up Enter" "p Up Enter ] ] ]" "s" "g" "u" "u PgDn" "?" "Tab Right" "Tab Right Right"
           "Tab Right Right Right" "Tab Right Right Right Right" "3" "z" "Tab z" "Tab Tab z" "f" ": h1 ping")
fi

# one line per case: size <TAB> target <TAB> keys <TAB> at
{
    for f in scenarios/*.nl; do
        lab=$(basename "$f" .nl)
        for size in $SIZES; do
            for v in "${VIEWS[@]}"; do
                printf '%s\t%s\t%s\t%s\n' "$size" "$lab" "$v" "3s"
            done
        done
    done
    for size in $SIZES 44x12 60x16 200x60; do
        for s in menu catalog guide modules wizard demos open; do
            printf '%s\t%s\t%s\t%s\n' "$size" "$s" "" ""
        done
        printf '%s\t%s\t%s\t%s\n' "$size" catalog "Enter" ""
        printf '%s\t%s\t%s\t%s\n' "$size" catalog "Down Enter Right" ""
        printf '%s\t%s\t%s\t%s\n' "$size" catalog "/ tcp" ""
        printf '%s\t%s\t%s\t%s\n' "$size" catalog "Tab Tab Tab" ""
        printf '%s\t%s\t%s\t%s\n' "$size" guide "Right PgDn PgDn" ""
        printf '%s\t%s\t%s\t%s\n' "$size" guide "/ routing" ""
        printf '%s\t%s\t%s\t%s\n' "$size" modules "/ tcp" ""
        printf '%s\t%s\t%s\t%s\n' "$size" open "nothing-here Enter Enter" ""
        printf '%s\t%s\t%s\t%s\n' "$size" demos "Down x Down Down Down Down Down Down Right Enter" ""
    done
    # too small for anything: a notice, not a broken frame
    for size in 20x6 43x11 39x11; do
        printf '%s\t%s\t%s\t%s\n' "$size" 101-ping "" "1s"
        printf '%s\t%s\t%s\t%s\n' "$size" menu "" ""
    done
} >"$TMP/cases"

check_one() {
    IFS=$'\t' read -r size target keys at <<<"$1"
    w=${size%x*}
    args=(snapshot "$target" --size "$size" --check)
    [ -n "$keys" ] && args+=(--keys "$keys")
    [ -n "$at" ] && args+=(--at "$at" --seed 1)
    if ! out=$("$BIN" "${args[@]}" 2>&1 >"$TMP/frame.$$"); then
        printf 'FAIL  %s %s [%s]: %s\n' "$target" "$size" "$keys" "$(printf '%s' "$out" | head -3 | tr '\n' ' ')"
        return
    fi
    # rows: as many as the screen, none wider
    rows=$(wc -l <"$TMP/frame.$$")
    h=${size#*x}
    [ "$rows" -eq "$h" ] || printf 'FAIL  %s %s [%s]: %s rows instead of %s\n' "$target" "$size" "$keys" "$rows" "$h"
    widest=$(wc -L <"$TMP/frame.$$")      # display width of the widest row
    [ "$widest" -le "$w" ] || printf 'FAIL  %s %s [%s]: a row is %s columns wide, the screen %s\n' "$target" "$size" "$keys" "$widest" "$w"
    rm -f "$TMP/frame.$$"
}
export -f check_one
export BIN TMP

total=$(wc -l <"$TMP/cases")
tr '\n' '\0' <"$TMP/cases" | xargs -0 -P "$JOBS" -I{} bash -c 'check_one "$1"' _ {} >"$TMP/result"
fail=$(grep -c '^FAIL' "$TMP/result" || true)
head -40 "$TMP/result"
printf '%s screens, %s failed\n' "$total" "$fail"
[ "$fail" -eq 0 ]
