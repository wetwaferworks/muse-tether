#!/bin/sh
# Muse Tether Operator's Toolkit console smoke test (bench
# tooling; not part of the product).
#
# Drives the console harness (tests/console_harness.c: the real
# dispatch.c, gate, and journal, with tether_tool_call delegating
# to server/console.c exactly as the coordinator's wiring will)
# over stdio and checks:
#   tools/list carries all nine console tools
#   always-allow: a living session end to end (open in a confined
#     cwd, write, read the output back), a background job
#     (start/status/output), the session list, close
#   the journaling rule: output a command PRINTED (never part of
#     any command text) appears in results but never in the
#     journal; the journal records shell_read/job_output drains
#     as fact + size only
#   ask-first: shell_open, job_start, and shell_write fail
#     closed and are recorded under the house subjects (the
#     command text itself for the latter two); a malformed id
#     is refused before the gate and records nothing
#   grants: exact-subject grants pass exactly the granted calls
#     (open, one write line, the read); an ungranted line is
#     still refused
#   kill switch: with tether.stop present, dispatch closes the
#     connection before any console tool runs
#
# POSIX only in substance: the bench proves the /bin/sh process
# layer here. The Windows cmd.exe layer cross-compiles in the
# build check and awaits its live proof on the workstation.
#
# Usage: tests/smoke-console.sh [path-to-harness-binary]
set -u
BIN="${1:-build/console_harness}"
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
HOME_GRANT="$WORK/grant"
HOME_STOP="$WORK/stop"
ROOT="$WORK/root"
mkdir -p "$HOME_ALLOW" "$HOME_ASK" "$HOME_GRANT" "$HOME_STOP" "$ROOT"
printf 'file_root=%s\n' "$ROOT" > "$HOME_ALLOW/tether.conf"

INIT='{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2024-11-05","capabilities":{},"clientInfo":{"name":"smoke-console","version":"0"}}}'
LIST='{"jsonrpc":"2.0","id":2,"method":"tools/list"}'
call() { # call <id> <tool> <arguments-json>
    printf '{"jsonrpc":"2.0","id":%s,"method":"tools/call","params":{"name":"%s","arguments":%s}}' "$1" "$2" "$3"
}
run() { # run <home> <mode> <request-lines...>
    HOME_DIR="$1"; MODE="$2"; shift 2
    printf '%s\n' "$INIT" "$@" \
        | MUSE_TETHER_HOME="$HOME_DIR" MUSE_TETHER_PERMISSION_MODE="$MODE" "$BIN"
}

# --- tools/list -----------------------------------------------------------
OUT_LIST="$(run "$HOME_ALLOW" always-allow "$LIST")"
for t in shell_open shell_write shell_read shell_close shell_sessions \
         job_start job_status job_output job_kill; do
    check "tools/list has $t" "$OUT_LIST" "\"name\":\"$t\""
done

# --- always-allow: the living session and the job --------------------------
# The printed markers are assembled by the shell at run time
# (sess-$(printf %s QR) prints sess-QR) so the exact output
# strings never appear inside any command text: that is what
# makes the journal checks below meaningful.
OPEN="$(call 10 shell_open "{\"cwd\":\"$ROOT\"}")"
WRITE1="$(call 11 shell_write '{"session":"s1","text":"echo sess-$(printf %s QR)"}')"
READ1="$(call 12 shell_read '{"session":"s1"}')"
JOB1="$(call 13 job_start '{"command":"echo job-$(printf %s QR)"}')"
JOBSTAT="$(call 14 job_status '{"job":"j1"}')"
JOBOUT="$(call 15 job_output '{"job":"j1"}')"
SESS="$(call 16 shell_sessions '{}')"
CLOSE="$(call 17 shell_close '{"session":"s1"}')"
OUT="$(run "$HOME_ALLOW" always-allow "$OPEN" "$WRITE1" "$READ1" \
        "$JOB1" "$JOBSTAT" "$JOBOUT" "$SESS" "$CLOSE")"
check "allow: shell_open returns s1 in the confined cwd" "$OUT" 'session: s1'
check "allow: session cwd is the confined root" "$OUT" "cwd: $ROOT"
check "allow: shell_read returns the printed output" "$OUT" 'sess-QR'
check "allow: job_start returns j1" "$OUT" 'job: j1'
check "allow: job_output collects the printed output" "$OUT" 'job-QR'
check "allow: shell_sessions counts the open session" "$OUT" 'count: 1'
check "allow: shell_close closes the session" "$OUT" 'session s1 closed'

JOURNAL="$HOME_ALLOW/tether.journal"
if [ -f "$JOURNAL" ]; then
    JTEXT="$(cat "$JOURNAL")"
    check_absent "journal: printed session output is never journaled" \
        "$JTEXT" 'sess-QR'
    check_absent "journal: printed job output is never journaled" \
        "$JTEXT" 'job-QR'
    check "journal: shell_read drain recorded as fact + size" "$JTEXT" \
        'shell_read result:'
    check "journal: the fact + size form says content not journaled" \
        "$JTEXT" '(content not journaled)'
    check "journal: the write's command line is the args summary" \
        "$JTEXT" 'shell_write'
else
    fail "journal file exists"
fi

# --- ask-first: fail closed, recorded, house subjects ----------------------
REQ_ASK="$HOME_ASK/permission-requests.log"
OUT_ASK="$(run "$HOME_ASK" ask-first \
    "$(call 20 shell_open '{}')" \
    "$(call 21 job_start '{"command":"echo gated-cmd"}')" \
    "$(call 22 shell_write '{"session":"s1","text":"echo gated-line"}')" \
    "$(call 23 shell_read '{"session":"banana"}')")"
N_REFUSED="$(printf '%s' "$OUT_ASK" | grep -o 'Permission not granted' | wc -l)"
if [ "$N_REFUSED" -eq 3 ]; then
    pass "ask-first: the three gated calls are refused"
else
    fail "ask-first: the three gated calls are refused (saw $N_REFUSED)"
fi
check "ask-first: the malformed id is refused before the gate" \
    "$OUT_ASK" 'not a well-formed'
if [ -f "$REQ_ASK" ]; then
    RTEXT="$(cat "$REQ_ASK")"
    check "ask-first: shell_open subject recorded" "$RTEXT" 'shell_open'
    check "ask-first: job_start subject is the command" "$RTEXT" 'echo gated-cmd'
    check "ask-first: shell_write subject is the line" "$RTEXT" 'echo gated-line'
    check_absent "ask-first: the malformed id recorded nothing" "$RTEXT" 'banana'
else
    fail "ask-first: permission-requests.log exists"
fi

# --- grants: exact subjects pass exactly what they name --------------------
cat > "$HOME_GRANT/grants.txt" <<'EOF'
shell_open
echo granted-line
shell_read s1
EOF
OUT_GRANT="$(run "$HOME_GRANT" ask-first \
    "$(call 30 shell_open '{}')" \
    "$(call 31 shell_write '{"session":"s1","text":"echo granted-line"}')" \
    "$(call 32 shell_read '{"session":"s1"}')" \
    "$(call 33 shell_write '{"session":"s1","text":"echo ungranted-line"}')")"
check "grants: the granted open passes" "$OUT_GRANT" 'session: s1'
check "grants: the granted line runs and reads back" "$OUT_GRANT" 'granted-line'
N_REFUSED_G="$(printf '%s' "$OUT_GRANT" | grep -o 'Permission not granted' | wc -l)"
if [ "$N_REFUSED_G" -eq 1 ]; then
    pass "grants: the ungranted line is still refused"
else
    fail "grants: the ungranted line is still refused (saw $N_REFUSED_G refusals)"
fi

# --- kill switch -------------------------------------------------------------
touch "$HOME_STOP/tether.stop"
OUT_STOP="$(run "$HOME_STOP" always-allow \
    "$(call 40 shell_open '{}')")"
check_absent "kill switch: no session opens" "$OUT_STOP" 'session: s1'
if [ -f "$HOME_STOP/tether.journal" ]; then
    check "kill switch: the journal records the stop" \
        "$(cat "$HOME_STOP/tether.journal")" 'tether.stop present'
else
    fail "kill switch: journal file exists"
fi

echo "---"
if [ "$FAILURES" -eq 0 ]; then
    echo "SMOKE-CONSOLE: all passed"
    exit 0
fi
echo "SMOKE-CONSOLE: $FAILURES failure(s)"
exit 1
