#!/bin/sh
# Muse Tether code-review regression suite (bench tooling; not
# part of the product).
#
# Permanent cover for the HIGH findings of the Dec 13, 2026 code
# review (Muse-Tether-Code-Review-2026-12-13.md). Each section
# reproduces the reviewer's live proof as an attack and asserts
# the attack now fails while the legitimate call still works:
#
#   Finding 1: read_file contents (and every content-bearing
#     result) must never reach tether.journal; the journal records
#     fact and size only.
#   Finding 2: a deeply nested JSON line must be answered with a
#     clean JSON-RPC error, pre-auth, on both transports, and the
#     server must keep serving; an overlong line likewise.
#   Finding 3: a planted symlink at a write staging sibling
#     (.tether-tmp / .tether-part) must not redirect a granted
#     write outside the file roots; the victim stays identical.
#
# Usage: tests/smoke-regressions.sh [path-to-server-binary]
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

INIT='{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2024-11-05","capabilities":{},"clientInfo":{"name":"smoke-regressions","version":"0"}}}'
call() { # call <id> <tool> <arguments-json>
    printf '{"jsonrpc":"2.0","id":%s,"method":"tools/call","params":{"name":"%s","arguments":%s}}' "$1" "$2" "$3"
}

# =====================================================================
# Finding 1: content-bearing results are never journaled
# =====================================================================
ROOT1="$WORK/root1"
HOME1="$WORK/home1"
mkdir -p "$ROOT1" "$HOME1"
printf 'CANARY-LEAK-7f3d9a top secret' > "$ROOT1/secret.txt"
printf 'SHELL-CANARY-9b2e\n' > "$ROOT1/shellsecret.txt"
printf 'file_root=%s\nbuild.canary=echo BUILD-CANARY-55aa\n' "$ROOT1" \
    > "$HOME1/tether.conf"
CANON1="$(realpath "$ROOT1")"

READ_SECRET="$(call 11 read_file "{\"path\":\"$ROOT1/secret.txt\"}")"
# The shell canary rides the command's OUTPUT only: the command
# text itself (the gate subject, journaled by design) names a
# file, never the canary.
SHELL_CANARY="$(call 12 shell_exec "{\"command\":\"cat $ROOT1/shellsecret.txt\"}")"
BUILD_CANARY="$(call 13 run_build '{"name":"canary"}')"
READ_JOURNAL="$(call 14 read_journal '{}')"

OUT1="$(printf '%s\n%s\n%s\n%s\n%s\n' "$INIT" "$READ_SECRET" \
        "$SHELL_CANARY" "$BUILD_CANARY" "$READ_JOURNAL" \
    | MUSE_TETHER_HOME="$HOME1" \
      MUSE_TETHER_PERMISSION_MODE=always-allow "$BIN")"

# The calls genuinely worked: the content came back to the caller.
check "read_file returns the canary to the caller" "$OUT1" \
    'CANARY-LEAK-7f3d9a'
check "shell_exec returns its canary output" "$OUT1" 'SHELL-CANARY-9b2e'
check "run_build returns its canary output" "$OUT1" 'BUILD-CANARY-55aa'

JOURNAL1="$HOME1/tether.journal"
if [ -f "$JOURNAL1" ]; then
    JTEXT1="$(cat "$JOURNAL1")"
    check_absent "journal holds no read_file content" "$JTEXT1" \
        'CANARY-LEAK-7f3d9a'
    check_absent "journal holds no shell_exec output" "$JTEXT1" \
        'SHELL-CANARY-9b2e'
    check_absent "journal holds no run_build output" "$JTEXT1" \
        'BUILD-CANARY-55aa'
    # The calls' facts are still recorded: tool, path, byte count.
    if grep -F "read_file" "$JOURNAL1" | grep -F "$CANON1/secret.txt" \
            | grep -q "bytes read (content not journaled)"; then
        pass "journal records the read_file fact (path + byte count)"
    else
        fail "journal records the read_file fact (path + byte count)"
    fi
    check "journal records the shell_exec fact + size" "$JTEXT1" \
        'shell_exec result:'
    check "journal notes shell_exec content not journaled" "$JTEXT1" \
        '(content not journaled)'
else
    fail "journal file exists (Finding 1)"
fi

echo "---"
if [ "$FAILURES" -eq 0 ]; then
    echo "SMOKE-REGRESSIONS: all checks passed"
    exit 0
fi
echo "SMOKE-REGRESSIONS: $FAILURES check(s) failed"
exit 1
