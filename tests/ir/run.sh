#!/bin/sh
# Compile each C-- fixture in this directory and execute the emitted MMC IR
# with tests/irsim.py. Each fixture has a matching .out file containing the
# exact expected stdout; an optional .in file supplies READ values.
#
# Usage: sh tests/ir/run.sh [path/to/parser]
set -eu

suite_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$suite_dir/../.." && pwd)
parser=${1:-"$root/Code/parser"}
python=${PYTHON:-python3}
sim="$root/tests/irsim.py"

tmp_ir=$(mktemp)
tmp_out=$(mktemp)
tmp_err=$(mktemp)
trap 'rm -f "$tmp_ir" "$tmp_out" "$tmp_err"' 0
trap 'exit 1' HUP INT TERM

fail() {
    printf 'FAIL: %s\n' "$1" >&2
    [ -s "$tmp_out" ] && { printf '%s\n' '--- compiler output ---' >&2; cat "$tmp_out" >&2; }
    [ -s "$tmp_err" ] && { printf '%s\n' '--- simulator error ---' >&2; cat "$tmp_err" >&2; }
    exit 1
}

status=0
for source in "$suite_dir"/*.cmm; do
    [ -f "$source" ] || continue
    name=${source##*/}
    name=${name%.cmm}
    expected="$suite_dir/$name.out"
    input="$suite_dir/$name.in"
    [ -f "$expected" ] || fail "$name: missing $name.out"

    : >"$tmp_out"
    : >"$tmp_err"
    status=0
    "$parser" "$source" "$tmp_ir" >"$tmp_out" 2>&1 || status=$?
    [ "$status" -eq 0 ] || fail "$name: compiler exited $status"
    grep -q '^Error type ' "$tmp_out" && fail "$name: compiler diagnostics"
    grep -q '^Cannot translate:' "$tmp_out" && fail "$name: lowering diagnostics"
    [ -s "$tmp_ir" ] || fail "$name: compiler produced no IR"

    if [ -f "$input" ]; then
        status=0
        "$python" "$sim" --stdin "$input" "$tmp_ir" >"$tmp_out" 2>"$tmp_err" || status=$?
    else
        status=0
        "$python" "$sim" "$tmp_ir" >"$tmp_out" 2>"$tmp_err" || status=$?
    fi
    [ "$status" -eq 0 ] || fail "$name: simulator exited $status"

    if ! diff -u "$expected" "$tmp_out" >/dev/null 2>&1; then
        printf 'FAIL: %s: output mismatch\n' "$name" >&2
        diff -u "$expected" "$tmp_out" >&2 || true
        exit 1
    fi
    printf 'PASS: %s\n' "$name"
done
