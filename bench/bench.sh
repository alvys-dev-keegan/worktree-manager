#!/bin/bash
# Usage: bench/bench.sh <binary> <label> [runs]
# Times the two heavy paths separately: worktree state (git/gh/du) and chat transcript parsing.
BIN="$1"; LABEL="${2:-run}"; RUNS="${3:-5}"
for mode in --state-only --chats-only; do
  for i in $(seq "$RUNS"); do
    /usr/bin/time -l "$BIN" "$mode" >/dev/null 2>"${TMPDIR:-/tmp}/bench.$$" 
    real=$(awk '/ real /{print $1}' "${TMPDIR:-/tmp}/bench.$$")
    user=$(awk '/ real /{print $3}' "${TMPDIR:-/tmp}/bench.$$")
    sys=$(awk '/ real /{print $5}' "${TMPDIR:-/tmp}/bench.$$")
    rss=$(awk '/maximum resident/{printf "%.0f", $1/1048576}' "${TMPDIR:-/tmp}/bench.$$")
    echo "$LABEL,$mode,$i,$real,$user,$sys,$rss"
  done
done
rm -f "${TMPDIR:-/tmp}/bench.$$"
