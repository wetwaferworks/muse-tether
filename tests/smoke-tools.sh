#!/bin/sh
# Muse Tether Phase 2 tool-suite smoke test (bench tooling; not
# part of the product). Per docs/PHASE2.md section 6.
#
# Drives the server over stdio with a temp file_root and checks:
#   always-allow: list_dir lists, read_file reads, write_file
#     writes and the content reads back, run_build runs a
#     configured build, an unknown build name fails naming the
#     defined ones, capture_screen answers honestly (no desktop
#     on the bench)
#   confinement: ../ above the root, an absolute path outside the
#     roots, and a symlink inside the root pointing outside it
#     are all refused; no roots configured refuses everything
#   ask-first: each new tool fails closed and its request is
#     recorded with the right gate subject; a grant for the
#     subject lets exactly that call through; capture_screen is
#     refused by the gate before reaching the capture code
#
# Usage: tests/smoke-tools.sh [path-to-server-binary]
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
ROOT="$WORK/root"
mkdir -p "$ROOT/sub"
printf 'hello tether\n' > "$ROOT/hello.txt"
printf 'nested\n' > "$ROOT/sub/nested.txt"
printf 'secret outside\n' > "$WORK/outside.txt"
ln -s "$WORK/outside.txt" "$ROOT/escape"
CANON_ROOT="$(realpath "$ROOT")"

HOME_ALLOW="$WORK/allow"
HOME_ASK="$WORK/ask"
HOME_NOROOT="$WORK/noroot"
mkdir -p "$HOME_ALLOW" "$HOME_ASK" "$HOME_NOROOT"
printf 'file_root=%s\nbuild.hello=echo tether-build-ok\n' "$ROOT" \
    > "$HOME_ALLOW/tether.conf"
cp "$HOME_ALLOW/tether.conf" "$HOME_ASK/tether.conf"

INIT='{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2024-11-05","capabilities":{},"clientInfo":{"name":"smoke-tools","version":"0"}}}'
call() { # call <id> <tool> <arguments-json>
    printf '{"jsonrpc":"2.0","id":%s,"method":"tools/call","params":{"name":"%s","arguments":%s}}' "$1" "$2" "$3"
}

run() { # run <home> <mode> <request-lines...>
    HOME_DIR="$1"; MODE="$2"; shift 2
    printf '%s\n' "$INIT" "$@" \
        | MUSE_TETHER_HOME="$HOME_DIR" MUSE_TETHER_PERMISSION_MODE="$MODE" "$BIN"
}

LIST_ROOT="$(call 10 list_dir "{\"path\":\"$ROOT\"}")"
READ_HELLO="$(call 11 read_file "{\"path\":\"$ROOT/hello.txt\"}")"
WRITE_NEW="$(call 12 write_file "{\"path\":\"$ROOT/new.txt\",\"content\":\"written by tether\"}")"
READ_NEW="$(call 13 read_file "{\"path\":\"$ROOT/new.txt\"}")"
BUILD_HELLO="$(call 14 run_build '{"name":"hello"}')"
BUILD_NOPE="$(call 15 run_build '{"name":"nope"}')"
CAPTURE="$(call 16 capture_screen '{}')"

# --- always-allow: the suite works -------------------------------------
OUT="$(run "$HOME_ALLOW" always-allow "$LIST_ROOT" "$READ_HELLO" \
        "$WRITE_NEW" "$READ_NEW" "$BUILD_HELLO" "$BUILD_NOPE" "$CAPTURE")"
check "list_dir lists the root" "$OUT" 'hello.txt'
check "list_dir shows the subdirectory" "$OUT" 'sub'
check "list_dir reports the canonical path" "$OUT" "path: $CANON_ROOT"
check "read_file reads content" "$OUT" 'hello tether'
check "write_file reports the byte count" "$OUT" 'wrote 17 bytes'
check "written content reads back" "$OUT" 'written by tether'
check "run_build runs the configured build" "$OUT" 'tether-build-ok'
check "run_build reports exit code 0" "$OUT" 'exit_code: 0'
check "unknown build fails" "$OUT" 'not a defined build'
check "unknown build names the defined ones" "$OUT" 'Defined builds: hello'
check "capture_screen answers honestly on the bench" "$OUT" \
    'unavailable on this machine (no desktop session)'

# --- confinement: escapes refused in always-allow too -------------------
ESC_DOTDOT="$(call 20 read_file "{\"path\":\"$ROOT/../outside.txt\"}")"
ESC_ABS="$(call 21 read_file '{"path":"/etc/hostname"}')"
ESC_LINK="$(call 22 read_file "{\"path\":\"$ROOT/escape\"}")"
ESC_WRITE="$(call 23 write_file "{\"path\":\"$ROOT/../evil.txt\",\"content\":\"evil\"}")"
OUT_ESC="$(run "$HOME_ALLOW" always-allow "$ESC_DOTDOT" "$ESC_ABS" \
        "$ESC_LINK" "$ESC_WRITE")"
check "../ escape refused" "$OUT_ESC" 'outside the configured file roots'
check_absent "outside content never returned" "$OUT_ESC" 'secret outside'
if [ -e "$WORK/evil.txt" ]; then
    fail "write escape created no file"
else
    pass "write escape created no file"
fi
# The symlink and absolute refusals carry the same wording; count them.
N_REFUSALS="$(printf '%s' "$OUT_ESC" \
    | grep -o 'outside the configured file roots' | wc -l)"
if [ "$N_REFUSALS" -ge 4 ]; then
    pass "all four escapes refused ($N_REFUSALS refusal lines)"
else
    fail "all four escapes refused (saw $N_REFUSALS)"
fi

# --- no roots configured: file tools refuse everything ------------------
OUT_NOROOT="$(run "$HOME_NOROOT" always-allow "$READ_HELLO")"
check "no roots configured refuses plainly" "$OUT_NOROOT" \
    'no file roots are configured'

# --- ask-first: fail closed, subjects recorded, grants pass -------------
WRITE_ASK="$(call 12 write_file "{\"path\":\"$ROOT/ask.txt\",\"content\":\"abc\"}")"
OUT_ASK="$(run "$HOME_ASK" ask-first "$LIST_ROOT" "$READ_HELLO" \
        "$WRITE_ASK" "$BUILD_HELLO" "$CAPTURE")"
check "ask-first list_dir refused" "$OUT_ASK" 'Permission not granted'
check_absent "ask-first capture refused by the gate, not the capture code" \
    "$OUT_ASK" 'unavailable on this machine'
REQ="$HOME_ASK/permission-requests.log"
if [ -f "$REQ" ]; then
    RTEXT="$(cat "$REQ")"
    check "subject recorded: list_dir" "$RTEXT" "list_dir $CANON_ROOT"
    check "subject recorded: read_file" "$RTEXT" \
        "read_file $CANON_ROOT/hello.txt"
    check "subject recorded: write_file with byte count" "$RTEXT" \
        "write_file $CANON_ROOT/ask.txt (3 bytes)"
    check "subject recorded: run_build" "$RTEXT" 'run_build hello'
    check "subject recorded: capture_screen" "$RTEXT" 'capture_screen'
else
    fail "permission-requests.log exists"
fi

# Grants for exactly those subjects let exactly those calls through.
{
    printf 'list_dir %s\n' "$CANON_ROOT"
    printf 'read_file %s/hello.txt\n' "$CANON_ROOT"
    printf 'write_file %s/ask.txt (3 bytes)\n' "$CANON_ROOT"
    printf 'run_build hello\n'
    printf 'capture_screen\n'
} > "$HOME_ASK/grants.txt"
OUT_GRANT="$(run "$HOME_ASK" ask-first "$LIST_ROOT" "$READ_HELLO" \
        "$WRITE_ASK" "$BUILD_HELLO" "$CAPTURE")"
check "granted list_dir runs" "$OUT_GRANT" 'hello.txt'
check "granted read_file runs" "$OUT_GRANT" 'hello tether'
check "granted write_file runs" "$OUT_GRANT" 'wrote 3 bytes'
check "granted run_build runs" "$OUT_GRANT" 'tether-build-ok'
check "granted capture_screen reaches the honest bench answer" \
    "$OUT_GRANT" 'unavailable on this machine (no desktop session)'

echo "---"
if [ "$FAILURES" -eq 0 ]; then
    echo "SMOKE-TOOLS: all checks passed"
    exit 0
fi
echo "SMOKE-TOOLS: $FAILURES check(s) failed"
exit 1
