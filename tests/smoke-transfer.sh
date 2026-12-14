#!/bin/sh
# Muse Tether Phase 4 F-06 transfer smoke test (bench tooling;
# not part of the product).
#
# Two layers:
#   1. The transfer unit/integration test binary (build/test_transfer)
#      must have passed; this script runs the wire-level layer.
#   2. Wire level: the harness server (tests/transfer_harness.c:
#      the REAL listener + dispatch + gate + journal, with the
#      transfer tools routed the way the coordinator's tools.c
#      wiring will route them) runs on loopback via the listener's
#      MUSE_TETHER_LISTEN_ADDR test hook, exactly as
#      tests/smoke-listener.sh does. The bench client
#      (client/tether-put) then moves a multi-chunk binary
#      artifact two ways:
#        a. directly over TCP, and
#        b. through an HTTP CONNECT proxy (tests/fake_connect_proxy.c)
#           standing in for the runtime proxy on port 3130 of
#           docs/TAILNET-CLIENT.md section 3.
#      Both arrivals are hash-checked byte for byte. A third run
#      against an ask-first harness must fail closed at
#      transfer_begin with the subject recorded.
#
# What this does NOT prove: the real tailnet (the bench is not
# joined; that step is JD's, docs/TAILNET-CLIENT.md section 6).
#
# Usage: tests/smoke-transfer.sh [harness-binary] [client-binary] [proxy-binary]
set -u
cd "$(dirname "$0")/.."
HARNESS="${1:-build/transfer_harness}"
CLIENT="${2:-build/tether-put}"
PROXY="${3:-build/fake_connect_proxy}"
FAILURES=0

pass() { echo "PASS: $1"; }
fail() { echo "FAIL: $1"; FAILURES=$((FAILURES + 1)); }
check() { # check <label> <haystack> <needle>
    case "$2" in
        *"$3"*) pass "$1" ;;
        *) fail "$1 (missing: $3)" ;;
    esac
}

for b in "$HARNESS" "$CLIENT" "$PROXY"; do
    if [ ! -x "$b" ]; then
        echo "FAIL: missing test binary $b (run tests/build-check.sh)"
        exit 1
    fi
done

WORK="$(mktemp -d)"
PIDS=""
cleanup() {
    for p in $PIDS; do kill "$p" 2>/dev/null; done
    rm -rf "$WORK"
}
trap cleanup EXIT

ROOT="$WORK/root"
mkdir -p "$ROOT"
# A 300,001-byte binary artifact (deterministic, NULs included).
python3 - "$WORK/artifact.bin" <<'PYEOF'
import sys
n = 300001
buf = bytearray(n)
x = 987654321
for i in range(n):
    x = (x * 1103515245 + 12345) & 0x7FFFFFFF
    buf[i] = (x >> 16) & 0xFF
buf[0] = 0
buf[n // 2] = 0
open(sys.argv[1], "wb").write(bytes(buf))
PYEOF
ART_SHA="$(sha256sum "$WORK/artifact.bin" | awk '{print $1}')"

free_port() {
    python3 -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1",0)); print(s.getsockname()[1]); s.close()'
}

TOKEN="smoke-transfer-token-456"

start_harness() { # start_harness <home> <port> <mode>
    mkdir -p "$1"
    printf 'listen=on\nlisten_port=%s\npairing_token=%s\nfile_root=%s\n' \
        "$2" "$TOKEN" "$ROOT" > "$1/tether.conf"
    MUSE_TETHER_HOME="$1" MUSE_TETHER_LISTEN_ADDR=127.0.0.1 \
    MUSE_TETHER_PERMISSION_MODE="$3" \
        "$HARNESS" > "$WORK/harness-$2.log" 2>&1 &
    PIDS="$PIDS $!"
    i=0
    while [ $i -lt 50 ]; do
        if [ -f "$1/tether.journal" ] && grep -q listening "$1/tether.journal"; then
            return 0
        fi
        sleep 0.1
        i=$((i + 1))
    done
    return 1
}

# --- a. direct TCP, always-allow -------------------------------------------
PORT_A="$(free_port)"
HOME_A="$WORK/home-a"
if start_harness "$HOME_A" "$PORT_A" always-allow; then
    pass "harness listening on loopback (direct run)"
else
    fail "harness listening on loopback (direct run)"
fi
OUT_A="$("$CLIENT" --host 127.0.0.1 --port "$PORT_A" --token "$TOKEN" \
    --file "$WORK/artifact.bin" --dest "$ROOT/arrived-direct.bin" 2>&1)"
echo "$OUT_A"
check "direct transfer reports verified" "$OUT_A" "verified: yes"
if [ -f "$ROOT/arrived-direct.bin" ]; then
    GOT="$(sha256sum "$ROOT/arrived-direct.bin" | awk '{print $1}')"
    if [ "$GOT" = "$ART_SHA" ]; then
        pass "direct arrival hash matches the artifact"
    else
        fail "direct arrival hash matches the artifact ($GOT != $ART_SHA)"
    fi
else
    fail "direct arrival file exists"
fi
if [ -e "$ROOT/arrived-direct.bin.tether-part" ]; then
    fail "no partial sibling left after a verified direct transfer"
else
    pass "no partial sibling left after a verified direct transfer"
fi

# --- b. through the CONNECT proxy ------------------------------------------
PORT_B="$(free_port)"
PPORT="$(free_port)"
HOME_B="$WORK/home-b"
if start_harness "$HOME_B" "$PORT_B" always-allow; then
    pass "harness listening on loopback (proxy run)"
else
    fail "harness listening on loopback (proxy run)"
fi
"$PROXY" "$PPORT" > "$WORK/proxy.log" 2>&1 &
PIDS="$PIDS $!"
sleep 0.3
OUT_B="$("$CLIENT" --host 127.0.0.1 --port "$PORT_B" --token "$TOKEN" \
    --proxy "127.0.0.1:$PPORT" \
    --file "$WORK/artifact.bin" --dest "$ROOT/arrived-proxy.bin" 2>&1)"
echo "$OUT_B"
check "proxy transfer reports verified" "$OUT_B" "verified: yes"
if [ -f "$ROOT/arrived-proxy.bin" ]; then
    GOT="$(sha256sum "$ROOT/arrived-proxy.bin" | awk '{print $1}')"
    if [ "$GOT" = "$ART_SHA" ]; then
        pass "proxy arrival hash matches the artifact"
    else
        fail "proxy arrival hash matches the artifact ($GOT != $ART_SHA)"
    fi
else
    fail "proxy arrival file exists"
fi
# The journal carries chunk summaries (counts, sizes, hashes), never content.
if [ -f "$HOME_B/tether.journal" ]; then
    JTEXT="$(cat "$HOME_B/tether.journal")"
    check "journal carries transfer_begin summary" "$JTEXT" 'transfer_begin'
    check "journal carries chunk summaries" "$JTEXT" 'chunk 4/5'
    check "journal summaries carry the manifest hash prefix" "$JTEXT" \
        "sha256 $(printf '%s' "$ART_SHA" | cut -c1-12)"
else
    fail "harness journal exists"
fi

# --- c. ask-first fails closed over the wire --------------------------------
PORT_C="$(free_port)"
HOME_C="$WORK/home-c"
if start_harness "$HOME_C" "$PORT_C" ask-first; then
    pass "harness listening on loopback (ask-first run)"
else
    fail "harness listening on loopback (ask-first run)"
fi
OUT_C="$("$CLIENT" --host 127.0.0.1 --port "$PORT_C" --token "$TOKEN" \
    --file "$WORK/artifact.bin" --dest "$ROOT/arrived-ask.bin" 2>&1)"
echo "$OUT_C"
check "ask-first client run fails" "$OUT_C" 'Permission not granted'
if [ -e "$ROOT/arrived-ask.bin" ]; then
    fail "ask-first refusal created no destination file"
else
    pass "ask-first refusal created no destination file"
fi
if [ -f "$HOME_C/permission-requests.log" ]; then
    RTEXT="$(cat "$HOME_C/permission-requests.log")"
    check "ask-first subject recorded over the wire" "$RTEXT" \
        'transfer_begin '
    check "ask-first request carries origin tailnet" "$RTEXT" 'tailnet'
else
    fail "ask-first permission-requests.log exists"
fi

echo "---"
if [ "$FAILURES" -eq 0 ]; then
    echo "SMOKE-TRANSFER: all checks passed"
    exit 0
fi
echo "SMOKE-TRANSFER: $FAILURES check(s) failed"
exit 1
