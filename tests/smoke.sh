#!/bin/sh
# Muse Tether server smoke test (bench tooling; not part of the product).
#
# Drives build/tether-server over stdio with JSON-RPC lines and checks:
#   1. initialize handshake
#   2. tools/list carries all nine tools (the four v1 tools plus
#      the Phase 2 suite: list_dir, read_file, write_file,
#      run_build, capture_screen)
#   3. machine_status succeeds
#   4. shell_exec runs under always-allow
#   4b. ten repeated short commands each keep their output (the
#       pipe-drain regression: fast commands used to lose theirs)
#   5. shell_exec fails closed under ask-first with no grant, and the
#      pending request is recorded
#   6. the journal recorded the calls
#   7. the kill switch stops the server before it answers
#
# Usage: tests/smoke.sh [path-to-server-binary]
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

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
HOME_ALLOW="$WORK/allow"
HOME_ASK="$WORK/ask"
HOME_STOP="$WORK/stop"
mkdir -p "$HOME_ALLOW" "$HOME_ASK" "$HOME_STOP"

INIT='{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2024-11-05","capabilities":{},"clientInfo":{"name":"smoke","version":"0"}}}'
LIST='{"jsonrpc":"2.0","id":2,"method":"tools/list"}'
MACHINE='{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"machine_status","arguments":{}}}'
SHELL='{"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"shell_exec","arguments":{"command":"echo tether-smoke-ok"}}}'

# --- always-allow run: handshake, list, machine, shell -------------------
OUT_ALLOW="$(printf '%s\n%s\n%s\n%s\n' "$INIT" "$LIST" "$MACHINE" "$SHELL" \
    | MUSE_TETHER_HOME="$HOME_ALLOW" MUSE_TETHER_PERMISSION_MODE=always-allow "$BIN")"

check "initialize handshake names the server" "$OUT_ALLOW" '"name":"muse-tether"'
check "initialize echoes protocol version" "$OUT_ALLOW" '"protocolVersion":"2024-11-05"'
check "tools/list has shell_exec" "$OUT_ALLOW" '"name":"shell_exec"'
check "tools/list has repo_status" "$OUT_ALLOW" '"name":"repo_status"'
check "tools/list has machine_status" "$OUT_ALLOW" '"name":"machine_status"'
check "tools/list has read_journal" "$OUT_ALLOW" '"name":"read_journal"'
check "tools/list has list_dir" "$OUT_ALLOW" '"name":"list_dir"'
check "tools/list has read_file" "$OUT_ALLOW" '"name":"read_file"'
check "tools/list has write_file" "$OUT_ALLOW" '"name":"write_file"'
check "tools/list has run_build" "$OUT_ALLOW" '"name":"run_build"'
check "tools/list has capture_screen" "$OUT_ALLOW" '"name":"capture_screen"'
check "machine_status reports cpus" "$OUT_ALLOW" 'cpus:'
check "machine_status carries the listener line" "$OUT_ALLOW" 'listener: off'
check "machine_status is not an error" "$OUT_ALLOW" '"isError":false'
check "shell_exec ran under always-allow" "$OUT_ALLOW" 'tether-smoke-ok'
check "shell_exec reports exit code 0" "$OUT_ALLOW" 'exit_code: 0'

# --- repeated short commands: output must survive the child exiting -------
# Regression cover for the Windows pipe-drain race (Cortana's setup
# report, issue 2): a fast command writes its output and exits at
# once, and a reader that stops at process exit loses what is still
# buffered in the pipe. Ten short commands, each with its own marker;
# every marker must come back.
LOOP_REQ=""
i=1
while [ $i -le 10 ]; do
    LOOP_REQ="$LOOP_REQ{\"jsonrpc\":\"2.0\",\"id\":$((100 + i)),\"method\":\"tools/call\",\"params\":{\"name\":\"shell_exec\",\"arguments\":{\"command\":\"echo tether-loop-$i\"}}}
"
    i=$((i + 1))
done
OUT_LOOP="$(printf '%s' "$LOOP_REQ" \
    | MUSE_TETHER_HOME="$HOME_ALLOW" MUSE_TETHER_PERMISSION_MODE=always-allow "$BIN")"
i=1
while [ $i -le 10 ]; do
    check "short command $i keeps its output" "$OUT_LOOP" "tether-loop-$i"
    i=$((i + 1))
done

# --- journal --------------------------------------------------------------
JOURNAL="$HOME_ALLOW/tether.journal"
if [ -f "$JOURNAL" ]; then
    JTEXT="$(cat "$JOURNAL")"
    check "journal recorded shell_exec" "$JTEXT" 'shell_exec'
    check "journal recorded machine_status" "$JTEXT" 'machine_status'
    check "journal recorded server start" "$JTEXT" 'start'
else
    fail "journal file exists"
fi

# --- ask-first run: shell must fail closed --------------------------------
OUT_ASK="$(printf '%s\n%s\n' "$INIT" "$SHELL" \
    | MUSE_TETHER_HOME="$HOME_ASK" MUSE_TETHER_PERMISSION_MODE=ask-first "$BIN")"

check "ask-first shell_exec is an error" "$OUT_ASK" '"isError":true'
check "ask-first explains the refusal" "$OUT_ASK" 'Permission not granted'
if [ -f "$HOME_ASK/permission-requests.log" ]; then
    RTEXT="$(cat "$HOME_ASK/permission-requests.log")"
    check "pending request recorded" "$RTEXT" 'PENDING'
    check "pending request names the command" "$RTEXT" 'echo tether-smoke-ok'
else
    fail "permission-requests.log exists"
fi

# A grant added to grants.txt lets the same command through (allow forever).
printf 'echo *\n' > "$HOME_ASK/grants.txt"
OUT_GRANT="$(printf '%s\n%s\n' "$INIT" "$SHELL" \
    | MUSE_TETHER_HOME="$HOME_ASK" MUSE_TETHER_PERMISSION_MODE=ask-first "$BIN")"
check "grants.txt pattern lets the command run" "$OUT_GRANT" 'tether-smoke-ok'

# --- kill switch ------------------------------------------------------------
touch "$HOME_STOP/tether.stop"
OUT_STOP="$(printf '%s\n' "$INIT" \
    | MUSE_TETHER_HOME="$HOME_STOP" MUSE_TETHER_PERMISSION_MODE=always-allow "$BIN")"
if [ -z "$OUT_STOP" ]; then
    pass "kill switch: server exits without answering"
else
    fail "kill switch: server answered despite tether.stop"
fi

echo "---"
if [ "$FAILURES" -eq 0 ]; then
    echo "SMOKE: all checks passed"
    exit 0
fi
echo "SMOKE: $FAILURES check(s) failed"
exit 1
