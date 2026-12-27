#!/bin/sh
# Compile each C-- fixture in this directory and execute the emitted IR.
# CMM_TEST_BACKEND selects mips (default, via spim), mmc (via
# tests/irsim.py), or llvm (via clang and tests/llvm/runtime.c).
# CMM_OPT_LEVELS selects optimization levels to run (default "0 1 2"). Each
# fixture has a matching .out file containing the exact expected stdout;
# optional .in supplies READ values. A trailing comment
#
#     // @requires[ARRAY_PARAMS=1 STRUCT_VARS=1]
#
# lists FEATURE_ENABLE_* settings that must match for the fixture to run.
# Metadata comments are stripped before compiling.
#
# Usage: sh tests/ir/run.sh [path/to/parser]
set -eu

suite_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$suite_dir/../.." && pwd)
parser=${1:-"$root/Code/parser"}
backend=${CMM_TEST_BACKEND:-mips}
opt_levels=${CMM_OPT_LEVELS-"0 1 2"}
clang=${CLANG:-clang}
spim=${SPIM:-spim}
python=${PYTHON:-python3}
sim="$root/tests/irsim.py"
tmp_spim=$(mktemp)
llvm_runtime="$root/tests/llvm/runtime.c"

# Feature values come from the environment (set by Code/makefile) and fall
# back to Code/features.mk when the script is invoked directly.
features_file="$root/Code/features.mk"
feature_defaults=$(awk -F'[[:space:]]*[?]?=[[:space:]]*' \
    '$1 ~ /^FEATURE_/ { print $1, $2 }' "$features_file")
while read -r name value; do
    [ -n "$name" ] || continue
    eval ": \"\${$name:=$value}\""
done <<EOF
$feature_defaults
EOF

feature_value() {
    name=$1
    case $name in
    '' | *[!A-Z0-9_]*) return 1 ;;
    esac
    eval "value=\${FEATURE_ENABLE_$name:-}"
    [ -n "$value" ] || return 1
    printf '%s' "$value"
}

requirements() {
    awk '
        /^[[:space:]]*\/\/[[:space:]]*@requires/ {
            line = $0
            sub(/^[[:space:]]*\/\/[[:space:]]*@requires[[:space:]]*/, "", line)
            sub(/^\[/, "", line)
            sub(/\].*$/, "", line)
            print line
        }
    ' "$1"
}

strip_metadata() {
    awk '!/^[[:space:]]*\/\/[[:space:]]*@requires/' "$1" >"$2"
}

tmp_ir=$(mktemp)
tmp_out=$(mktemp)
tmp_err=$(mktemp)
tmp_source=$(mktemp)
tmp_exe=$(mktemp)
tmp_runtime=$(mktemp)
trap 'rm -f "$tmp_ir" "$tmp_out" "$tmp_err" "$tmp_source" "$tmp_exe" "$tmp_runtime" "$tmp_spim"' 0
trap 'exit 1' HUP INT TERM

fail() {
    printf 'FAIL: %s\n' "$1" >&2
    [ -s "$tmp_out" ] && { printf '%s\n' '--- compiler output ---' >&2; cat "$tmp_out" >&2; }
    [ -s "$tmp_err" ] && { printf '%s\n' '--- execution error ---' >&2; cat "$tmp_err" >&2; }
    exit 1
}

if [ "$backend" = llvm ]; then
    command -v "$clang" >/dev/null 2>&1 || {
        printf 'SKIP: %s not found for LLVM tests\n' "$clang" >&2
        exit 0
    }
    "$clang" -Wno-override-module -c "$llvm_runtime" -o "$tmp_runtime" ||
        fail "cannot build LLVM test runtime"
fi
if [ "$backend" = mips ]; then
    command -v "$spim" >/dev/null 2>&1 || {
        printf 'SKIP: %s not found for MIPS tests\n' "$spim" >&2
        exit 0
    }
fi
[ -n "$opt_levels" ] || fail "CMM_OPT_LEVELS is empty"
# Validate selected optimization levels before running fixtures.
validated_levels=0
for opt_level in $opt_levels; do
    case $opt_level in
    0 | 1 | 2) validated_levels=$((validated_levels + 1)) ;;
    *) fail "invalid optimization level '$opt_level'" ;;
    esac
done
[ "$validated_levels" -gt 0 ] || fail "CMM_OPT_LEVELS is empty"


status=0
for source in "$suite_dir"/*.cmm; do
    [ -f "$source" ] || continue
    name=${source##*/}
    name=${name%.cmm}
    expected="$suite_dir/$name.out"
    input="$suite_dir/$name.in"
    [ -f "$expected" ] || fail "$name: missing $name.out"

    skip=0
    for clause in $(requirements "$source"); do
        case $clause in
        *=*) ;;
        *) fail "$name: malformed requirement '$clause'" ;;
        esac
        feature=${clause%%=*}
        want=${clause#*=}
        got=$(feature_value "$feature") ||
            fail "$name: unknown feature '$feature'"
        if [ "$got" != "$want" ]; then
            skip=1
            break
        fi
    done
    if [ "$skip" -eq 1 ]; then
        printf 'SKIP: %s (feature requirements not met)\n' "$name"
        continue
    fi

    strip_metadata "$source" "$tmp_source"
    for opt_level in $opt_levels; do
        : >"$tmp_ir"
        : >"$tmp_out"
        : >"$tmp_err"
        status=0
        "$parser" -i cmm -O"$opt_level" -b "$backend" "$tmp_source" "$tmp_ir" \
            >"$tmp_out" 2>&1 || status=$?
        [ "$status" -eq 0 ] || fail "$name (-O$opt_level): compiler exited $status"
        grep -q '^Error type ' "$tmp_out" &&
            fail "$name (-O$opt_level): compiler diagnostics"
        grep -q '^Cannot translate:' "$tmp_out" &&
            fail "$name (-O$opt_level): lowering diagnostics"
        [ -s "$tmp_ir" ] || fail "$name (-O$opt_level): compiler produced no IR"

        if [ "$backend" = llvm ]; then
            status=0
            "$clang" -Wno-override-module -x ir "$tmp_ir" -x none "$tmp_runtime" \
                -o "$tmp_exe" >"$tmp_out" 2>"$tmp_err" || status=$?
            [ "$status" -eq 0 ] || fail "$name (-O$opt_level): clang exited $status"
            status=0
            if [ -f "$input" ]; then
                "$tmp_exe" <"$input" >"$tmp_out" 2>"$tmp_err" || status=$?
            else
                "$tmp_exe" >"$tmp_out" 2>"$tmp_err" || status=$?
            fi
            [ "$status" -eq 0 ] || fail "$name (-O$opt_level): LLVM executable exited $status"
        elif [ "$backend" = mips ]; then
            status=0
            if [ -f "$input" ]; then
                "$spim" -quiet -file "$tmp_ir" <"$input" >"$tmp_spim" 2>"$tmp_err" || status=$?
            else
                "$spim" -quiet -file "$tmp_ir" </dev/null >"$tmp_spim" 2>"$tmp_err" || status=$?
            fi
            [ "$status" -eq 0 ] || fail "$name (-O$opt_level): spim exited $status"
            awk 'NR == 1 && /^Loaded: / { next } { print }' "$tmp_spim" >"$tmp_out"
        elif [ -f "$input" ]; then
            status=0
            "$python" "$sim" --stdin "$input" "$tmp_ir" >"$tmp_out" 2>"$tmp_err" || status=$?
            [ "$status" -eq 0 ] || fail "$name (-O$opt_level): simulator exited $status"
        else
            status=0
            "$python" "$sim" "$tmp_ir" >"$tmp_out" 2>"$tmp_err" || status=$?
            [ "$status" -eq 0 ] || fail "$name (-O$opt_level): simulator exited $status"
        fi

        if ! diff -u "$expected" "$tmp_out" >/dev/null 2>&1; then
            printf 'FAIL: %s (-O%s): output mismatch\n' "$name" "$opt_level" >&2
            diff -u "$expected" "$tmp_out" >&2 || true
            exit 1
        fi
        if [ "$opt_level" = 0 ]; then
            printf 'PASS: %s\n' "$name"
        else
            printf 'PASS: %s (-O%s)\n' "$name" "$opt_level"
        fi
    done
done
