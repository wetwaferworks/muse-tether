#!/bin/sh
# Muse Tether Phase 4 server-hands smoke test (bench tooling; not
# part of the product). Per docs/OPENBOT-FEATURE-MAP.md F-09/F-10.
#
# Drives the server over stdio and checks:
#   tools/list carries the five new tools (list_windows,
#     list_processes, process_control, clipboard_read,
#     clipboard_write)
#   always-allow: every new tool answers honestly unavailable on
#     the bench (no Windows desktop), never a fabricated result
#   ask-first: each new gate subject fails closed and is recorded
#     with the right subject; the gate fires before the platform
#     code (no unavailable answer leaks through a refusal);
#     process_stop is its own class (a process_focus grant does
#     not pass a stop call)
#   grants: an exact grant for each subject lets exactly that
#     call through to the honest bench answer
#   clipboard discipline: clipboard_write's content never appears
#     in the journal or the result text (fact and size only)
#
# Usage: tests/smoke-hands.sh [path-to-server-binary]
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
HOME_ALLOW="$WORK/allow"
HOME_ASK="$WORK/ask"
HOME_FOCUS="$WORK/focus"
mkdir -p "$HOME_ALLOW" "$HOME_ASK" "$HOME_FOCUS"

INIT='{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2024-11-05","capabilities":{},"clientInfo":{"name":"smoke-hands","version":"0"}}}'
LIST='{"jsonrpc":"2.0","id":2,"method":"tools/list"}'
call() { # call <id> <tool> <arguments-json>
    printf '{"jsonrpc":"2.0","id":%s,"method":"tools/call","params":{"name":"%s","arguments":%s}}' "$1" "$2" "$3"
}
run() { # run <home> <mode> <request-lines...>
    HOME_DIR="$1"; MODE="$2"; shift 2
    printf '%s\n' "$INIT" "$@" \
        | MUSE_TETHER_HOME="$HOME_DIR" MUSE_TETHER_PERMISSION_MODE="$MODE" "$BIN"
}

SECRET='hands-secret-98765'
LW="$(call 10 list_windows '{}')"
LP="$(call 11 list_processes '{}')"
PSTART="$(call 12 process_control '{"action":"start","path":"example.exe"}')"
PFOCUS="$(call 13 process_control '{"action":"focus","pid":4242}')"
PSTOP="$(call 14 process_control '{"action":"stop","pid":4242}')"
CREAD="$(call 15 clipboard_read '{}')"
CWRITE="$(call 16 clipboard_write "{\"text\":\"$SECRET\"}")"

# --- tools/list ---------------------------------------------------------
OUT_LIST="$(run "$HOME_ALLOW" always-allow "$LIST")"
check "F-09 tools/list has list_windows" "$OUT_LIST" '"name":"list_windows"'
check "F-09 tools/list has list_processes" "$OUT_LIST" '"name":"list_processes"'
check "F-09 tools/list has process_control" "$OUT_LIST" '"name":"process_control"'
check "F-10 tools/list has clipboard_read" "$OUT_LIST" '"name":"clipboard_read"'
check "F-10 tools/list has clipboard_write" "$OUT_LIST" '"name":"clipboard_write"'

# --- always-allow: honest unavailable on the bench ----------------------
OUT="$(run "$HOME_ALLOW" always-allow "$LW" "$LP" "$PSTART" "$PFOCUS" \
        "$PSTOP" "$CREAD" "$CWRITE")"
N_UNAVAIL="$(printf '%s' "$OUT" | grep -o 'unavailable on this machine' | wc -l)"
if [ "$N_UNAVAIL" -ge 7 ]; then
    pass "F-09/F-10 all seven calls answer honestly unavailable ($N_UNAVAIL)"
else
    fail "F-09/F-10 all seven calls answer honestly unavailable (saw $N_UNAVAIL)"
fi
check_absent "F-10 clipboard_write never echoes its content" "$OUT" "$SECRET"
JOURNAL="$HOME_ALLOW/tether.journal"
if [ -f "$JOURNAL" ]; then
    check_absent "F-10 clipboard content is never journaled" \
        "$(cat "$JOURNAL")" "$SECRET"
    check "F-10 journal records clipboard_write by size" \
        "$(cat "$JOURNAL")" 'clipboard_write (18 bytes)'
else
    fail "journal file exists"
fi

# --- ask-first: fail closed, subjects recorded --------------------------
OUT_ASK="$(run "$HOME_ASK" ask-first "$LW" "$LP" "$PSTART" "$PFOCUS" \
        "$PSTOP" "$CREAD" "$CWRITE")"
check "F-09 ask-first refusals explain themselves" "$OUT_ASK" \
    'Permission not granted'
check_absent "F-09/F-10 gate fires before the platform code" \
    "$OUT_ASK" 'unavailable on this machine'
REQ="$HOME_ASK/permission-requests.log"
if [ -f "$REQ" ]; then
    RTEXT="$(cat "$REQ")"
    check "subject recorded: list_windows" "$RTEXT" 'list_windows'
    check "subject recorded: list_processes" "$RTEXT" 'list_processes'
    check "subject recorded: process_start" "$RTEXT" 'process_start example.exe'
    check "subject recorded: process_focus" "$RTEXT" 'process_focus 4242'
    check "subject recorded: process_stop (its own class)" "$RTEXT" \
        'process_stop 4242'
    check "subject recorded: clipboard_read" "$RTEXT" 'clipboard_read'
    check "subject recorded: clipboard_write with byte count" "$RTEXT" \
        'clipboard_write (18 bytes)'
    check_absent "F-10 recorded subject carries no clipboard content" \
        "$RTEXT" "$SECRET"
else
    fail "permission-requests.log exists"
fi

# --- termination is its own class: a focus grant does not pass stop -----
printf 'process_focus 4242\n' > "$HOME_FOCUS/grants.txt"
OUT_FOCUS="$(run "$HOME_FOCUS" ask-first "$PFOCUS" "$PSTOP")"
# The focus call passes its gate and reaches the honest bench
# answer; the stop call is still refused. Both facts ride one
# output: count the two markers.
check "granted process_focus reaches the bench answer" "$OUT_FOCUS" \
    'unavailable on this machine'
check "process_stop still refused under a focus-only grant" "$OUT_FOCUS" \
    'Subject: process_stop 4242'

# --- grants pass exactly the granted calls -------------------------------
{
    printf 'list_windows\n'
    printf 'list_processes\n'
    printf 'process_start example.exe\n'
    printf 'process_focus 4242\n'
    printf 'process_stop 4242\n'
    printf 'clipboard_read\n'
    printf 'clipboard_write (18 bytes)\n'
} > "$HOME_ASK/grants.txt"
OUT_GRANT="$(run "$HOME_ASK" ask-first "$LW" "$LP" "$PSTART" "$PFOCUS" \
        "$PSTOP" "$CREAD" "$CWRITE")"
N_GRANT_UNAVAIL="$(printf '%s' "$OUT_GRANT" \
    | grep -o 'unavailable on this machine' | wc -l)"
if [ "$N_GRANT_UNAVAIL" -ge 7 ]; then
    pass "F-09/F-10 granted calls all reach the bench answer ($N_GRANT_UNAVAIL)"
else
    fail "F-09/F-10 granted calls all reach the bench answer (saw $N_GRANT_UNAVAIL)"
fi

echo "---"
if [ "$FAILURES" -eq 0 ]; then
    echo "SMOKE-HANDS: all checks passed"
    exit 0
fi
echo "SMOKE-HANDS: $FAILURES check(s) failed"
exit 1
