#!/bin/sh
# Muse Tether Phase 4 input-control smoke test (bench tooling;
# not part of the product). Per docs/OPENBOT-FEATURE-MAP.md F-01.
#
# Drives the input harness (tests/input_harness.c: the real
# dispatch.c, gate, and journal, with tether_tool_call delegating
# to server/input.c exactly as the coordinator's wiring will)
# over stdio and checks:
#   tools/list carries the five acting tools plus input_status
#   always-allow: every acting tool answers honestly unavailable
#     on the bench (no Windows desktop), never a fabricated result
#   ask-first: each subject fails closed and is recorded with the
#     right subject; the gate fires before the platform code (no
#     unavailable answer leaks through a refusal)
#   grants: an exact grant for each subject lets exactly that
#     call through to the honest bench answer; a grant for one
#     subject does not pass another
#   the journaling rule: a marker string typed through type_text
#     and a password-shaped key_press appear in neither the
#     journal, the permission-requests.log, nor any result text;
#     the journal records type_text by character count only
#   key_press grammar: a free-text spec is refused as unknown
#     key names (named keys only)
#   input_status: reports the announcement/yield state, ungated
#   kill switch: with tether.stop present, dispatch closes the
#     connection before any input tool runs
#
# Usage: tests/smoke-input.sh [path-to-harness-binary]
set -u
BIN="${1:-build/input_harness}"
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
HOME_ONE="$WORK/one"
HOME_STOP="$WORK/stop"
mkdir -p "$HOME_ALLOW" "$HOME_ASK" "$HOME_ONE" "$HOME_STOP"

INIT='{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2024-11-05","capabilities":{},"clientInfo":{"name":"smoke-input","version":"0"}}}'
LIST='{"jsonrpc":"2.0","id":2,"method":"tools/list"}'
call() { # call <id> <tool> <arguments-json>
    printf '{"jsonrpc":"2.0","id":%s,"method":"tools/call","params":{"name":"%s","arguments":%s}}' "$1" "$2" "$3"
}
run() { # run <home> <mode> <request-lines...>
    HOME_DIR="$1"; MODE="$2"; shift 2
    printf '%s\n' "$INIT" "$@" \
        | MUSE_TETHER_HOME="$HOME_DIR" MUSE_TETHER_PERMISSION_MODE="$MODE" "$BIN"
}

MARKER='input-secret-31337'
MOVE="$(call 10 mouse_move '{"x":120,"y":340}')"
CLICK="$(call 11 mouse_click '{"button":"left","x":10,"y":20}')"
SCROLL="$(call 12 mouse_scroll '{"delta":-3}')"
KEYS="$(call 13 key_press '{"keys":"ctrl+shift+esc"}')"
TYPE="$(call 14 type_text "{\"text\":\"$MARKER\"}")"
STATUS="$(call 15 input_status '{}')"

# --- tools/list ---------------------------------------------------------
OUT_LIST="$(run "$HOME_ALLOW" always-allow "$LIST")"
check "F-01 tools/list has mouse_move" "$OUT_LIST" '"name":"mouse_move"'
check "F-01 tools/list has mouse_click" "$OUT_LIST" '"name":"mouse_click"'
check "F-01 tools/list has mouse_scroll" "$OUT_LIST" '"name":"mouse_scroll"'
check "F-01 tools/list has key_press" "$OUT_LIST" '"name":"key_press"'
check "F-01 tools/list has type_text" "$OUT_LIST" '"name":"type_text"'
check "F-01 tools/list has input_status" "$OUT_LIST" '"name":"input_status"'

# --- always-allow: honest unavailable on the bench ----------------------
OUT="$(run "$HOME_ALLOW" always-allow "$MOVE" "$CLICK" "$SCROLL" \
        "$KEYS" "$TYPE" "$STATUS")"
N_UNAVAIL="$(printf '%s' "$OUT" | grep -o 'unavailable on this machine' | wc -l)"
if [ "$N_UNAVAIL" -ge 5 ]; then
    pass "F-01 all five acting tools answer honestly unavailable ($N_UNAVAIL)"
else
    fail "F-01 all five acting tools answer honestly unavailable (saw $N_UNAVAIL)"
fi
check_absent "F-01 type_text never echoes its content" "$OUT" "$MARKER"
check "F-01 input_status reports the state, ungated" "$OUT" 'remote_input:'
check "F-01 input_status names local-input detection honestly" "$OUT" \
    'local_input_detection: unavailable on this machine'
JOURNAL="$HOME_ALLOW/tether.journal"
if [ -f "$JOURNAL" ]; then
    JTEXT="$(cat "$JOURNAL")"
    check_absent "F-01 typed content is never journaled" "$JTEXT" "$MARKER"
    check "F-01 journal records type_text by count only" "$JTEXT" \
        'type_text (18 chars)'
    check "F-01 journal records the mouse_move coordinates" "$JTEXT" \
        'mouse_move to (120, 340)'
    check "F-01 journal records the key_press subject" "$JTEXT" \
        'key_press ctrl+shift+esc'
else
    fail "journal file exists"
fi

# --- ask-first: fail closed, subjects recorded --------------------------
OUT_ASK="$(run "$HOME_ASK" ask-first "$MOVE" "$CLICK" "$SCROLL" \
        "$KEYS" "$TYPE")"
check "F-01 ask-first refusals explain themselves" "$OUT_ASK" \
    'Permission not granted'
check_absent "F-01 gate fires before the platform code" \
    "$OUT_ASK" 'unavailable on this machine'
check_absent "F-01 refusal never echoes typed content" "$OUT_ASK" "$MARKER"
REQ="$HOME_ASK/permission-requests.log"
if [ -f "$REQ" ]; then
    RTEXT="$(cat "$REQ")"
    check "subject recorded: mouse_move" "$RTEXT" 'mouse_move'
    check "subject recorded: mouse_click" "$RTEXT" 'mouse_click'
    check "subject recorded: mouse_scroll" "$RTEXT" 'mouse_scroll'
    check "subject recorded: key_press with the chord" "$RTEXT" \
        'key_press ctrl+shift+esc'
    check "subject recorded: type_text with char count" "$RTEXT" \
        'type_text (18 chars)'
    check_absent "F-01 recorded subjects carry no typed content" \
        "$RTEXT" "$MARKER"
else
    fail "permission-requests.log exists"
fi

# --- key_press grammar: free text cannot be spelled through it ----------
BADKEYS="$(call 16 key_press "{\"keys\":\"$MARKER\"}")"
OUT_BAD="$(run "$HOME_ALLOW" always-allow "$BADKEYS")"
check "F-01 key_press refuses a free-text spec" "$OUT_BAD" \
    'unknown key name in the chord'
JTEXT2="$(cat "$HOME_ALLOW/tether.journal")"
check_absent "F-01 the refused spec is never journaled" "$JTEXT2" "$MARKER"

# --- grants pass exactly the granted calls -------------------------------
{
    printf 'mouse_move\n'
    printf 'mouse_click\n'
    printf 'mouse_scroll\n'
    printf 'key_press ctrl+shift+esc\n'
    printf 'type_text (18 chars)\n'
} > "$HOME_ASK/grants.txt"
OUT_GRANT="$(run "$HOME_ASK" ask-first "$MOVE" "$CLICK" "$SCROLL" \
        "$KEYS" "$TYPE")"
N_GRANT_UNAVAIL="$(printf '%s' "$OUT_GRANT" \
    | grep -o 'unavailable on this machine' | wc -l)"
if [ "$N_GRANT_UNAVAIL" -ge 5 ]; then
    pass "F-01 granted calls all reach the bench answer ($N_GRANT_UNAVAIL)"
else
    fail "F-01 granted calls all reach the bench answer (saw $N_GRANT_UNAVAIL)"
fi

# --- one grant passes exactly one subject --------------------------------
printf 'mouse_move\n' > "$HOME_ONE/grants.txt"
OUT_ONE="$(run "$HOME_ONE" ask-first "$MOVE" "$CLICK")"
check "F-01 the granted mouse_move reaches the bench answer" "$OUT_ONE" \
    'unavailable on this machine'
check "F-01 mouse_click stays refused under a mouse_move-only grant" \
    "$OUT_ONE" 'Subject: mouse_click'

# --- kill switch: tether.stop stops input like every tool ----------------
: > "$HOME_STOP/tether.stop"
OUT_STOP="$(run "$HOME_STOP" always-allow "$MOVE" "$TYPE")"
check_absent "F-01 kill switch: no input tool runs" "$OUT_STOP" \
    'unavailable on this machine'
check_absent "F-01 kill switch: no result is served" "$OUT_STOP" \
    '"result"'
SJOURNAL="$HOME_STOP/tether.journal"
if [ -f "$SJOURNAL" ]; then
    check "F-01 kill switch is journaled by dispatch" \
        "$(cat "$SJOURNAL")" 'kill switch'
else
    fail "kill-switch journal file exists"
fi

echo "---"
if [ "$FAILURES" -eq 0 ]; then
    echo "SMOKE-INPUT: all checks passed"
    exit 0
fi
echo "SMOKE-INPUT: $FAILURES check(s) failed"
exit 1
