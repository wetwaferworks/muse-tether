#!/bin/sh
# Muse Tether Phase 4 browser smoke test (bench tooling; not part
# of the product). Per docs/OPENBOT-FEATURE-MAP.md F-13, with the
# config half of F-12.
#
# The browser tools themselves route through the coordinator's
# tools.c wiring (server/browser.c carries the fragment), so this
# smoke exercises what the bench can reach end to end today:
#   F-13: a tether.conf browser_downloads_root joins the file
#     roots at config load, so the EXISTING F-05 tools list and
#     read downloads with no new path machinery; the gate still
#     applies (ask-first refuses without a grant, a grant passes
#     exactly that call); a path outside every root still refuses
#   F-12: browser_profile.<name> lines and browser_exe load
#     without disturbing the server (the profile logic itself is
#     unit-tested in tests/test_browser.c)
#
# Usage: tests/smoke-browser.sh [path-to-server-binary]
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
check_absent() {
    case "$2" in
        *"$3"*) fail "$1 (unexpected: $3)" ;;
        *) pass "$1" ;;
    esac
}

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
HOME_ALLOW="$WORK/allow"
HOME_ASK="$WORK/ask"
DL="$WORK/downloads"
PROF="$WORK/prof-work"
mkdir -p "$HOME_ALLOW" "$HOME_ASK" "$DL" "$PROF"
printf 'downloaded payload\n' > "$DL/report.txt"

for H in "$HOME_ALLOW" "$HOME_ASK"; do
    {
        printf 'browser_downloads_root=%s\n' "$DL"
        printf 'browser_profile.work=%s\n' "$PROF"
        printf 'browser_exe=/nonexistent/browser\n'
    } > "$H/tether.conf"
done

INIT='{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2024-11-05","capabilities":{},"clientInfo":{"name":"smoke-browser","version":"0"}}}'
call() { # call <id> <tool> <arguments-json>
    printf '{"jsonrpc":"2.0","id":%s,"method":"tools/call","params":{"name":"%s","arguments":%s}}' "$1" "$2" "$3"
}
run() { # run <home> <mode> <request-lines...>
    HOME_DIR="$1"; MODE="$2"; shift 2
    printf '%s\n' "$INIT" "$@" \
        | MUSE_TETHER_HOME="$HOME_DIR" MUSE_TETHER_PERMISSION_MODE="$MODE" "$BIN"
}

LIST_DL="$(call 10 list_dir "{\"path\":\"$DL\"}")"
READ_DL="$(call 11 read_file "{\"path\":\"$DL/report.txt\"}")"
READ_OUTSIDE="$(call 12 read_file "{\"path\":\"/etc/hostname\"}")"

# --- always-allow: downloads reachable through F-05, nothing else ------
OUT="$(run "$HOME_ALLOW" always-allow "$LIST_DL" "$READ_DL" "$READ_OUTSIDE")"
check "F-13 list_dir reaches the downloads root" "$OUT" 'report.txt'
check "F-13 read_file reads a downloaded file" "$OUT" 'downloaded payload'
check "F-13 confinement still refuses outside every root" "$OUT" \
    'outside the configured file roots'

# --- ask-first: the gate applies to the downloads root too -------------
OUT_ASK="$(run "$HOME_ASK" ask-first "$READ_DL")"
check "F-13 ask-first refuses a downloads read without a grant" \
    "$OUT_ASK" 'Permission not granted'
check_absent "F-13 refused read leaks no file content" \
    "$OUT_ASK" 'downloaded payload'
printf 'read_file %s\n' "$DL/report.txt" > "$HOME_ASK/grants.txt"
OUT_GRANT="$(run "$HOME_ASK" ask-first "$READ_DL")"
check "F-13 an exact grant passes exactly that downloads read" \
    "$OUT_GRANT" 'downloaded payload'

echo "---"
if [ "$FAILURES" -eq 0 ]; then
    echo "SMOKE-BROWSER: all checks passed"
    exit 0
fi
echo "SMOKE-BROWSER: $FAILURES check(s) failed"
exit 1
