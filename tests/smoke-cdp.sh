#!/bin/sh
# Muse Tether F-11/F-12/F-13 live CDP smoke test (bench tooling;
# not part of the product).
#
# Stands up a REAL Chromium with --remote-debugging-port and a
# local HTTP page server, then drives the Tether server binary
# end to end over its stdio JSON-RPC:
#   browser_open attaches to the endpoint and navigates
#   browser_inspect returns the live page (title, text, elements)
#   browser_act click changes the page; inspect sees the change
#   browser_act type fills an input; inspect sees the value
#   browser_act navigate reaches a second page
#   a download lands in browser_downloads_root (F-13) and its
#     completion is tracked in browser_status
#   browser_takeover pauses act; the gated resume restores it
#   ask-first still refuses browser_open without a grant (the
#     CDP layer did not bypass the gate)
#
# Needs a Chromium-family binary: $CHROME, else
# /opt/meta-chromium/chrome, else chromium/google-chrome on PATH.
# Without one the script SKIPs (exit 0 with a SKIP line): the
# real-endpoint proof then awaits a machine that has one.
#
# Usage: tests/smoke-cdp.sh [path-to-server-binary]
set -u
BIN="${1:-build/tether-server}"

CHROME="${CHROME:-}"
if [ -z "$CHROME" ] && [ -x /opt/meta-chromium/chrome ]; then
    CHROME=/opt/meta-chromium/chrome
fi
if [ -z "$CHROME" ]; then
    for c in chromium chromium-browser google-chrome google-chrome-stable; do
        if command -v "$c" >/dev/null 2>&1; then CHROME="$(command -v "$c")"; break; fi
    done
fi
if [ -z "$CHROME" ]; then
    echo "SKIP: no Chromium-family binary on this bench; CDP live proof awaits one"
    exit 0
fi
if ! command -v python3 >/dev/null 2>&1; then
    echo "SKIP: python3 (page server) not available"
    exit 0
fi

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

CDP_PORT=19333
HTTP_PORT=19334
WORK="$(mktemp -d)"
WWW="$WORK/www"
DL="$WORK/downloads"
HOME_ALLOW="$WORK/allow"
HOME_ASK="$WORK/ask"
mkdir -p "$WWW" "$DL" "$HOME_ALLOW" "$HOME_ASK" "$WORK/profile"

cat > "$WWW/index.html" <<'EOF'
<!doctype html><title>Tether Test Page</title>
<h1 id="headline">Hello Tether</h1>
<button id="btn">Press me</button>
<p id="msg">not pressed</p>
<input id="name" type="text">
<a id="dl" href="file.bin" download>Download the file</a>
<script>
document.getElementById('btn').addEventListener('click', function () {
  document.getElementById('msg').textContent = 'pressed-ok';
});
</script>
EOF
cat > "$WWW/page2.html" <<'EOF'
<!doctype html><title>Second Page</title>
<h1>Page Two Marker</h1>
EOF
printf 'tether-download-payload\n' > "$WWW/file.bin"

printf 'browser_downloads_root=%s\n' "$DL" > "$HOME_ALLOW/tether.conf"
printf 'browser_downloads_root=%s\n' "$DL" > "$HOME_ASK/tether.conf"

python3 -m http.server "$HTTP_PORT" --directory "$WWW" --bind 127.0.0.1 \
    >/dev/null 2>&1 &
HTTP_PID=$!

# The bench's Chromium is the Hatch CVM build: it refuses to
# start without its WebGL domain policy switches (a contract
# file plus its SHA-256). Give it a minimal valid policy; the
# test pages need no WebGL. Other Chromiums take no extra args.
EXTRA_ARGS=""
if [ "$CHROME" = "/opt/meta-chromium/chrome" ]; then
    printf 'hatch-webgl-allowed-domains-v1\nexample.com\n' \
        > "$WORK/webgl-policy.txt"
    if command -v sha256sum >/dev/null 2>&1; then
        POLICY_SHA="$(sha256sum "$WORK/webgl-policy.txt" | cut -d' ' -f1)"
    else
        POLICY_SHA="$(python3 -c "
import hashlib
print(hashlib.sha256(open('$WORK/webgl-policy.txt','rb').read()).hexdigest())
")"
    fi
    EXTRA_ARGS="--hatch-webgl-allowed-domains-file=$WORK/webgl-policy.txt --hatch-webgl-allowed-domains-sha256=$POLICY_SHA"
fi

# The bench Chromium (158) enforces Local Network Access checks
# that refuse even DevTools-initiated navigations to loopback
# test servers (net::ERR_BLOCKED_BY_LOCAL_NETWORK_ACCESS_CHECKS;
# --disable-features=LocalNetworkAccessChecks does not lift it
# in this build). Classifying the test server's own endpoint as
# public for this throwaway instance is the documented testing
# override; it is a property of the bench harness, not of the
# Tether or of any real browsing.
EXTRA_ARGS="$EXTRA_ARGS --ip-address-space-overrides=127.0.0.1:$HTTP_PORT=public"

# shellcheck disable=SC2086 # EXTRA_ARGS is a deliberate word list
"$CHROME" --headless=new --disable-gpu --no-sandbox $EXTRA_ARGS \
    --remote-debugging-port="$CDP_PORT" \
    --user-data-dir="$WORK/profile" about:blank >/dev/null 2>&1 &
CHROME_PID=$!
cleanup() {
    kill "$HTTP_PID" "$CHROME_PID" 2>/dev/null
    # Give Chromium a moment to exit before its profile dir goes.
    i=0
    while [ "$i" -lt 10 ] && kill -0 "$CHROME_PID" 2>/dev/null; do
        sleep 0.2
        i=$((i + 1))
    done
    kill -9 "$CHROME_PID" 2>/dev/null
    rm -rf "$WORK"
}
trap cleanup EXIT

# The page server must be OURS: on a shared bench another
# process may already hold the port, and testing against its
# pages would fail (or worse, pass) for the wrong reasons.
PAGE_OK=0
i=0
while [ "$i" -lt 25 ]; do
    if python3 -c "
import urllib.request, sys
try:
    body = urllib.request.urlopen('http://127.0.0.1:$HTTP_PORT/index.html', timeout=1).read().decode()
    sys.exit(0 if 'Tether Test Page' in body else 1)
except Exception:
    sys.exit(1)
" 2>/dev/null; then
        PAGE_OK=1
        break
    fi
    i=$((i + 1))
    sleep 0.2
done
if [ "$PAGE_OK" -ne 1 ]; then
    fail "the smoke's page server did not come up on port $HTTP_PORT (port busy?)"
    echo "SMOKE-CDP: $FAILURES check(s) failed"
    exit 1
fi
pass "page server is up and serving the test pages"

# Wait for the DevTools endpoint to answer.
READY=0
i=0
while [ "$i" -lt 50 ]; do
    if python3 -c "
import urllib.request, sys
try:
    urllib.request.urlopen('http://127.0.0.1:$CDP_PORT/json/version', timeout=1)
except Exception:
    sys.exit(1)
" 2>/dev/null; then
        READY=1
        break
    fi
    i=$((i + 1))
    sleep 0.2
done
if [ "$READY" -ne 1 ]; then
    fail "Chromium DevTools endpoint never answered on port $CDP_PORT"
    echo "SMOKE-CDP: $FAILURES check(s) failed"
    exit 1
fi
pass "Chromium DevTools endpoint is up ($CHROME)"

INIT='{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2024-11-05","capabilities":{},"clientInfo":{"name":"smoke-cdp","version":"0"}}}'
call() { # call <id> <tool> <arguments-json>
    printf '{"jsonrpc":"2.0","id":%s,"method":"tools/call","params":{"name":"%s","arguments":%s}}' "$1" "$2" "$3"
}

OUT="$(
    {
        printf '%s\n' "$INIT"
        call 10 browser_open "{\"url\":\"http://127.0.0.1:$HTTP_PORT/index.html\"}"; echo
        call 11 browser_status '{}'; echo
        call 12 browser_inspect '{}'; echo
        call 13 browser_act '{"action":"click","selector":"#btn"}'; echo
        call 14 browser_inspect '{}'; echo
        call 15 browser_act '{"action":"type","selector":"#name","text":"Ada Lovelace"}'; echo
        call 16 browser_inspect '{}'; echo
        call 17 browser_act "{\"action\":\"navigate\",\"url\":\"http://127.0.0.1:$HTTP_PORT/page2.html\"}"; echo
        call 18 browser_inspect '{}'; echo
        call 19 browser_act "{\"action\":\"navigate\",\"url\":\"http://127.0.0.1:$HTTP_PORT/index.html\"}"; echo
        call 20 browser_act '{"action":"click","selector":"#dl"}'; echo
        # Poll status while the download lands.
        n=0
        while [ "$n" -lt 8 ]; do
            call 21 browser_status '{}'; echo
            sleep 1
            n=$((n + 1))
        done
        call 22 browser_takeover '{"action":"takeover"}'; echo
        call 23 browser_act '{"action":"click","selector":"#btn"}'; echo
        call 24 browser_takeover '{"action":"resume"}'; echo
        call 25 browser_act '{"action":"click","selector":"#btn"}'; echo
    } | MUSE_TETHER_HOME="$HOME_ALLOW" \
        MUSE_TETHER_PERMISSION_MODE=always-allow \
        MUSE_TETHER_CDP_ADDR="127.0.0.1:$CDP_PORT" \
        "$BIN"
)"

check "F-11 open attaches to the endpoint and navigates" "$OUT" \
    'via the DevTools endpoint'
check "F-11 status shows the live CDP session" "$OUT" 'cdp_connected: yes'
check "F-11 inspect returns the page title" "$OUT" 'title: Tether Test Page'
check "F-11 inspect returns page text" "$OUT" 'Hello Tether'
check "F-11 inspect lists interactive elements" "$OUT" 'button#btn'
check "F-11 click acts on the page" "$OUT" 'clicked #btn'
check "F-11 the click's effect is visible to inspect" "$OUT" 'pressed-ok'
check "F-11 type reports selector and byte count" "$OUT" \
    'typed 12 bytes into #name'
# (The raw output is JSON text, where the quotes in value="..."
# arrive escaped; the typed string itself is the proof.)
check "F-11 the typed value is in the page" "$OUT" 'Ada Lovelace'
check "F-11 navigate reaches the second page" "$OUT" \
    "navigated to http://127.0.0.1:$HTTP_PORT/page2.html"
check "F-11 inspect on the second page" "$OUT" 'Page Two Marker'
check "F-13 the download is tracked to completion" "$OUT" \
    'download: file.bin completed'
if [ -f "$DL/file.bin" ] &&
   grep -q 'tether-download-payload' "$DL/file.bin"; then
    pass "F-13 the downloaded file landed in the downloads root"
else
    fail "F-13 the downloaded file landed in the downloads root"
fi
check "U-11 takeover pauses act" "$OUT" 'taken over browser control'
check "U-11 resume restores act" "$OUT" 'clicked #btn'

# --- ask-first: the gate still stands in front of the CDP layer --------
OUT_ASK="$(
    {
        printf '%s\n' "$INIT"
        call 10 browser_open "{\"url\":\"http://127.0.0.1:$HTTP_PORT/index.html\"}"; echo
    } | MUSE_TETHER_HOME="$HOME_ASK" \
        MUSE_TETHER_PERMISSION_MODE=ask-first \
        MUSE_TETHER_CDP_ADDR="127.0.0.1:$CDP_PORT" \
        "$BIN"
)"
check "ask-first refuses browser_open without a grant (gate intact)" \
    "$OUT_ASK" 'Permission not granted'
check_absent "ask-first opened nothing" "$OUT_ASK" 'via the DevTools endpoint'

echo "---"
if [ "$FAILURES" -eq 0 ]; then
    echo "SMOKE-CDP: all checks passed"
    exit 0
fi
echo "SMOKE-CDP: $FAILURES check(s) failed"
exit 1
