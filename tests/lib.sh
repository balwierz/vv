#!/usr/bin/env bash
# Shared helpers for tests/run_tests.sh.

PASS=0
FAIL=0
SKIP=0

assert_eq_file() {
    # $1 = name, $2 = actual_file, $3 = golden_file
    # Normalise absolute fixture paths so goldens committed from one
    # checkout (e.g. /home/piotr/Sources/ParquetViewer/tests/data) match
    # output captured from another (e.g. /home/runner/work/vv/vv/tests/data
    # on GitHub-hosted CI). Strips everything up to and including
    # "/tests/data/" so the line reads "File: tests/data/tiny.parquet".
    # Also normalise the writer library version in the "Created by:" footer
    # (e.g. "parquet-cpp-arrow version 24.0.0") — fixtures are regenerated in CI
    # with whatever pyarrow is installed, so the exact version drifts and isn't
    # something vv controls or should diff on. The same goes for the compressed
    # size in the footer (parquet_info_check.py compares it with pyarrow's).
    local _a="$TMP/vv-test.a" _b="$TMP/vv-test.b"
    local _norm='s@(File: |/)/?[^[:space:]]*tests/data/@\1tests/data/@g; s@(parquet-cpp-arrow version )[0-9][0-9.]*@\1X@g; s@(Compressed: )[0-9][0-9.]* (B|KiB|MiB)@\1N@g'
    sed -E "$_norm" "$2" > "$_a"
    sed -E "$_norm" "$3" > "$_b"
    if diff -u "$_b" "$_a" > "$TMP/vv-test.diff" 2>&1; then
        PASS=$((PASS + 1))
        echo "  ok    $1"
    else
        FAIL=$((FAIL + 1))
        echo "  FAIL  $1"
        echo "     diff:"
        sed 's/^/       /' "$TMP/vv-test.diff" | head -40
    fi
}

# Run a command with its stdout/stderr attached to a pseudo-terminal, echoing
# the combined output. `script(1)` is the obvious tool but its syntax is
# mutually incompatible: util-linux wants `script -qec "cmd" /dev/null`,
# BSD/macOS wants `script -q /dev/null cmd args...`. python3's pty module is
# identical on both, and is already how the six tui_*.py harnesses work.
# Gate a block of assertions on optional external tools. A skipped block is
# ANNOUNCED and counted: silently vanishing assertions made the suite report
# "failed: 0" while running fewer checks than the reader assumed, which is how
# the samtools cross-checks went unrun on Linux CI for months.
#   usage:  if require "<label>" tool [tool...]; then ... fi
require() {
    local label="$1"; shift
    local missing=""
    local t
    for t in "$@"; do
        command -v "$t" >/dev/null 2>&1 || missing="$missing $t"
    done
    [ -z "$missing" ] && return 0
    SKIP=$((SKIP + 1))
    echo "  skip  $label (needs:$missing)"
    return 1
}

# A golden file that does not exist is a test failure, not a chance to create
# one from the binary under test. Prints the exact command to accept the output
# so an intentional change stays a deliberate, reviewable step.
missing_golden() {
    # $1 = name, $2 = actual_file
    FAIL=$((FAIL + 1))
    echo "  FAIL  $1 (no golden: $GOLDEN/$1.expected)"
    echo "     if this output is correct, accept it with:"
    echo "       cp $2 $GOLDEN/$1.expected"
}

run_on_pty() {
    python3 -c 'import pty, sys; sys.exit(pty.spawn(sys.argv[1:]))' "$@"
}

assert_contains() {
    # $1 = name, $2 = haystack, $3 = needle
    if printf '%s' "$2" | grep -qF -- "$3"; then
        PASS=$((PASS + 1))
        echo "  ok    $1"
    else
        FAIL=$((FAIL + 1))
        echo "  FAIL  $1 (missing '$3')"
        echo "       got: $2"
    fi
}

refute_contains() {
    # $1 = name, $2 = haystack, $3 = needle (must be ABSENT)
    if printf '%s' "$2" | grep -qF -- "$3"; then
        FAIL=$((FAIL + 1))
        echo "  FAIL  $1 (unexpected '$3')"
        echo "       got: $2"
    else
        PASS=$((PASS + 1))
        echo "  ok    $1"
    fi
}

assert_exit_zero() {
    # $1 = name, "$@" rest = command
    local name="$1"; shift
    if "$@" > /dev/null 2>&1; then
        PASS=$((PASS + 1))
        echo "  ok    $name"
    else
        local rc=$?                 # capture BEFORE the arithmetic clobbers it
        FAIL=$((FAIL + 1))
        echo "  FAIL  $name (exit $rc)"
    fi
}

assert_exit_code() {
    # $1 = name, $2 = expected exit code, "$@" rest = command.
    # Use for "clean error" paths — a crash would be >=128 (signal), which fails.
    local name="$1" want="$2"; shift 2
    "$@" > /dev/null 2>&1; local rc=$?
    if [ "$rc" = "$want" ]; then
        PASS=$((PASS + 1))
        echo "  ok    $name"
    else
        FAIL=$((FAIL + 1))
        echo "  FAIL  $name (exit $rc, want $want)"
    fi
}

assert_eq_file_inline() {
    # $1 = name, $2 = actual, $3 = expected (string equality)
    if [ "$2" = "$3" ]; then
        PASS=$((PASS + 1)); echo "  ok    $1"
    else
        FAIL=$((FAIL + 1)); echo "  FAIL  $1 (got '$2', want '$3')"
    fi
}

# Checks that are programs of their own (the pty-driven viewer checks and other
# tests/*_check.py), most of their time spent waiting: run beside the suite,
# VV_TEST_JOBS at a time (default: half the processors, 1 to 8), and reported by
# bg_collect in the order they were started.
#   usage:  bg_check NAME command args...
BG_NAMES=""
_ncpu=$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)
VV_TEST_JOBS=${VV_TEST_JOBS:-$(( _ncpu / 2 < 1 ? 1 : _ncpu / 2 > 8 ? 8 : _ncpu / 2 ))}
bg_dir() {   # $1 = name: a scratch directory for that check
    mkdir -p "$TMP/bg/$1"; echo "$TMP/bg/$1"
}
bg_check() {
    local name="$1"; shift
    mkdir -p "$TMP/bg"
    while [ "$(ls "$TMP/bg" | grep -c '\.running$')" -ge "$VV_TEST_JOBS" ]; do sleep 0.1; done
    BG_NAMES="$BG_NAMES $name"
    : > "$TMP/bg/$name.running"
    { "$@" > "$TMP/bg/$name.out" 2>&1; echo $? > "$TMP/bg/$name.rc"; rm -f "$TMP/bg/$name.running"; } &
}
bg_collect() {
    [ -n "$BG_NAMES" ] || return 0
    echo "── Checks run beside the suite ───────────────────────────"
    local name
    for name in $BG_NAMES; do
        while [ -e "$TMP/bg/$name.running" ]; do sleep 0.1; done
        cat "$TMP/bg/$name.out"
        if [ "$(cat "$TMP/bg/$name.rc" 2>/dev/null)" = 0 ]; then
            PASS=$((PASS + 1)); echo "  ok    $name"
        else
            FAIL=$((FAIL + 1)); echo "  FAIL  $name"
        fi
    done
}

summarize() {
    echo
    if [ "$SKIP" -gt 0 ]; then
        echo "passed: $PASS  failed: $FAIL  skipped blocks: $SKIP"
        echo "note: $SKIP block(s) were skipped for missing tools — those assertions did NOT run."
    else
        echo "passed: $PASS  failed: $FAIL"
    fi
    [ $FAIL -eq 0 ]
}
