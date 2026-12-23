#!/bin/sh
# Muse Tether Carl allow-all gate smoke test (bench tooling; not
# part of the product).
#
# Drives the server over stdio and checks the gate JD commissioned
# on 2026-12-23 (server/core.c, "the Carl allow-all gate"):
#   1. the gate is closed by default: ask-first refuses shell_exec
#      and the file tools with no grant, and gate_status says so
#   2. the local action `tether-server carl-gate open` opens it
#      (state file written, event journaled); no tool call opens it
#   3. under the open gate, shell_exec runs with no grant, a
#      background job runs end to end (job_start/job_output), and
#      list_dir/read_file answer inside the configured file root;
#      every gate allow is journaled; a path outside the roots is
#      still refused (confinement is not the gate's to waive)
#   4. a pattern-scoped gate (pattern= lines) covers only the
#      matching subjects
#   5. `carl-gate close` restores ask-first on the next call, and
#      the close is journaled
#   6. the kill switch overrides an open gate
#
# Usage: tests/smoke-gate.sh [path-to-server-binary]
set -u
BIN="${1:-build/tether-server}"
FAILURES=0

pass() { echo "PASS: $1"; }
fail() { echo "FAIL: $1"; FAILURES=$((FAILURES + 1)); }
check() { # check <label> <haystack> <needle>
    case "$2" in
        *"$3"*) pass "$1" ;;
        *) fail "$1 (missing: $3)" ;;
    esac
}
check_absent() { # check_absent <label> <haystack> <needle>
    case "$2" in
        *"$3"*) fail "$1 (unexpected: $3)" ;;
        *) pass "$1" ;;
    esac
}

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
HOME_G="$WORK/home"
FIX="$WORK/fixture"
OUTSIDE="$WORK/outside"
mkdir -p "$HOME_G" "$FIX" "$OUTSIDE"
echo 'carl-fixture-content' > "$FIX/carl.txt"
echo 'outside-content' > "$OUTSIDE/secret.txt"
printf 'permission_mode=ask-first\nfile_root=%s\n' "$FIX" > "$HOME_G/tether.conf"

INIT='{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2024-11-05","capabilities":{},"clientInfo":{"name":"smoke-gate","version":"0"}}}'
LIST='{"jsonrpc":"2.0","id":2,"method":"tools/list"}'
GATESTATUS='{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"gate_status","arguments":{}}}'
SHELL='{"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"shell_exec","arguments":{"command":"echo gate-probe-ok"}}}'

run_server() { # run_server <request-lines...>
    printf '%s\n' "$@" | MUSE_TETHER_HOME="$HOME_G" "$BIN"
}

# --- 1. closed by default -------------------------------------------------
OUT="$(run_server "$INIT" "$LIST" "$GATESTATUS" "$SHELL")"
check "tools/list has gate_status" "$OUT" '"name":"gate_status"'
check "gate_status reports the gate closed" "$OUT" 'carl_gate: closed'
check "closed gate: shell_exec refused" "$OUT" 'Permission not granted'

# --- 2. the local action opens the gate -----------------------------------
if MUSE_TETHER_HOME="$HOME_G" "$BIN" carl-gate open > "$WORK/cli-open.out" 2>&1; then
    pass "carl-gate open (local action) exits 0"
else
    fail "carl-gate open (local action) exits 0"
fi
check "CLI reports the gate open" "$(cat "$WORK/cli-open.out")" 'carl-gate: open'
if [ -f "$HOME_G/carl-gate.txt" ]; then
    pass "gate state file written in the data directory"
else
    fail "gate state file written in the data directory"
fi

# --- 3. under the open gate ----------------------------------------------
JOBSTART='{"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"job_start","arguments":{"command":"echo carl-job-ok"}}}'
JOBOUT='{"jsonrpc":"2.0","id":6,"method":"tools/call","params":{"name":"job_output","arguments":{"job":"j1"}}}'
LISTDIR="{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"tools/call\",\"params\":{\"name\":\"list_dir\",\"arguments\":{\"path\":\"$FIX\"}}}"
READFILE="{\"jsonrpc\":\"2.0\",\"id\":8,\"method\":\"tools/call\",\"params\":{\"name\":\"read_file\",\"arguments\":{\"path\":\"$FIX/carl.txt\"}}}"
READOUT="{\"jsonrpc\":\"2.0\",\"id\":9,\"method\":\"tools/call\",\"params\":{\"name\":\"read_file\",\"arguments\":{\"path\":\"$OUTSIDE/secret.txt\"}}}"
OUT="$(run_server "$GATESTATUS" "$SHELL" "$JOBSTART" "$JOBOUT" "$JOBOUT" "$LISTDIR" "$READFILE" "$READOUT")"
check "gate_status reports the gate open" "$OUT" 'carl_gate: open (allow-all)'
check "open gate: shell_exec runs with no grant" "$OUT" 'gate-probe-ok'
check "open gate: job_start starts a background job" "$OUT" 'job: j1'
check "open gate: job_output collects the job's output" "$OUT" 'carl-job-ok'
check "open gate: list_dir lists the fixture root" "$OUT" 'carl.txt'
check "open gate: read_file reads inside the root" "$OUT" 'carl-fixture-content'
check_absent "open gate: read outside the roots still refused" "$OUT" 'outside-content'

JTEXT="$(cat "$HOME_G/tether.journal")"
check "journal recorded the gate opening" "$JTEXT" 'open (local action)'
check "journal recorded a gate allow for the shell call" "$JTEXT" 'allowed under the Carl allow-all gate'
check "journal recorded the gate allow's subject" "$JTEXT" 'echo gate-probe-ok'

# --- 4. pattern-scoped gate -------------------------------------------------
printf 'open\npattern=echo scoped-*\n' > "$HOME_G/carl-gate.txt"
SCOPED_YES='{"jsonrpc":"2.0","id":10,"method":"tools/call","params":{"name":"shell_exec","arguments":{"command":"echo scoped-yes"}}}'
SCOPED_NO='{"jsonrpc":"2.0","id":11,"method":"tools/call","params":{"name":"shell_exec","arguments":{"command":"echo unscoped-no"}}}'
OUT="$(run_server "$GATESTATUS" "$SCOPED_YES" "$SCOPED_NO")"
check "pattern gate reports pattern-scoped" "$OUT" 'carl_gate: open (pattern-scoped)'
check "pattern gate: matching command runs" "$OUT" 'scoped-yes'
# The refusal text echoes the command, so absence of the marker
# proves nothing; absence of its executed-output block does.
check_absent "pattern gate: non-matching command does not run" "$OUT" 'output ---\necho unscoped-no'
check "pattern gate: non-matching command is refused" "$OUT" 'Permission not granted'

# --- 5. close restores ask-first -------------------------------------------
if MUSE_TETHER_HOME="$HOME_G" "$BIN" carl-gate close > "$WORK/cli-close.out" 2>&1; then
    pass "carl-gate close (local action) exits 0"
else
    fail "carl-gate close (local action) exits 0"
fi
OUT="$(run_server "$GATESTATUS" "$SHELL")"
check "closed gate reports closed" "$OUT" 'carl_gate: closed'
check "closed gate: shell_exec refused again" "$OUT" 'Permission not granted'
JTEXT="$(cat "$HOME_G/tether.journal")"
check "journal recorded the gate closing" "$JTEXT" 'close (local action)'

# --- 6. kill switch overrides an open gate ----------------------------------
MUSE_TETHER_HOME="$HOME_G" "$BIN" carl-gate open > /dev/null 2>&1
touch "$HOME_G/tether.stop"
OUT="$(run_server "$INIT")"
if [ -z "$OUT" ]; then
    pass "kill switch: server exits without answering despite the open gate"
else
    fail "kill switch: server answered despite tether.stop and the open gate"
fi

echo "---"
if [ "$FAILURES" -eq 0 ]; then
    echo "SMOKE-GATE: all checks passed"
    exit 0
fi
echo "SMOKE-GATE: $FAILURES check(s) failed"
exit 1
