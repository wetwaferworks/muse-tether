#!/bin/sh
# Muse Tether tailnet listener smoke test (bench tooling; not part
# of the product). Per docs/PHASE2.md section 6.
#
# Starts the server with its stdin held open on a FIFO (the server
# exits when stdin closes), tether.conf with listen=on, a pairing
# token, a free test port, MUSE_TETHER_LISTEN_ADDR=127.0.0.1 (the
# env test hook; a config file alone can never widen the bind) and
# MUSE_TETHER_PERMISSION_MODE=ask-first. Drives it over TCP with
# python3 and checks:
#   1. wrong token: error reply, dropped, failure journaled,
#      nothing dispatched, token values never journaled
#   2. a non-auth first line: dropped
#   3. right token: initialize answers, machine_status answers and
#      its text carries the "listener:" line ("fully connected
#      <peer>" during the call itself; the "listening
#      <addr>:<port>" form is asserted over stdio before any
#      client connects)
#   4. a gated shell_exec is refused and recorded in
#      permission-requests.log with origin tailnet (four-field line)
#   5. kill switch: with tether.stop present, a dispatched call
#      closes the connection unanswered
#   6. session reap (2026-12-30 wedge fix): with the idle bound
#      shortened to 2 s by the MUSE_TETHER_SESSION_IDLE_SECONDS
#      test hook, an authenticated session that goes silent is
#      reaped (its socket closes, a "session reaped" line is
#      journaled) and the slot is free for the next client
#
# Usage: tests/smoke-listener.sh [path-to-server-binary]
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
SRV_PID=""
cleanup() {
    if [ -n "$SRV_PID" ]; then kill "$SRV_PID" 2>/dev/null; fi
    exec 9>&- 2>/dev/null
    rm -rf "$WORK"
}
trap cleanup EXIT

HOME_L="$WORK/home"
mkdir -p "$HOME_L"
TOKEN="smoke-pairing-token-123"
WRONG="smoke-WRONG-token-999"
PORT="$(python3 -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1",0)); print(s.getsockname()[1]); s.close()')"
printf 'listen=on\nlisten_port=%s\npairing_token=%s\n' "$PORT" "$TOKEN" \
    > "$HOME_L/tether.conf"

FIFO="$WORK/stdin.fifo"
mkfifo "$FIFO"
MUSE_TETHER_HOME="$HOME_L" \
MUSE_TETHER_LISTEN_ADDR=127.0.0.1 \
MUSE_TETHER_PERMISSION_MODE=ask-first \
MUSE_TETHER_SESSION_IDLE_SECONDS=2 \
    "$BIN" < "$FIFO" > "$WORK/server-stdout.log" 2>&1 &
SRV_PID=$!
# Hold the FIFO open for writing so the server's stdin stays open.
exec 9>"$FIFO"

# Wait until the listener journals that it is listening.
i=0
LISTENING=""
while [ $i -lt 50 ]; do
    if [ -f "$HOME_L/tether.journal" ]; then
        LISTENING="$(cat "$HOME_L/tether.journal")"
        case "$LISTENING" in
            *listening*) break ;;
        esac
    fi
    sleep 0.1
    i=$((i + 1))
done
check "listener journals listening" "$LISTENING" 'listening'
check "listener bind override journaled" "$LISTENING" 'MUSE_TETHER_LISTEN_ADDR'

# While no client is connected, machine_status over stdio must
# report the listening state (docs/PHASE2.md section 4: the status
# is "listening <addr>:<port>" until a peer connects, then
# "connected <peer> (awaiting auth)" until it authenticates and
# "fully connected <peer>" after; the TCP section below asserts
# the fully connected form during its own call).
printf '%s\n%s\n' \
    '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{}}' \
    '{"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"machine_status","arguments":{}}}' \
    >&9
i=0
STDIO_OUT=""
while [ $i -lt 50 ]; do
    STDIO_OUT="$(cat "$WORK/server-stdout.log" 2>/dev/null)"
    case "$STDIO_OUT" in
        *listener:*) break ;;
    esac
    sleep 0.1
    i=$((i + 1))
done
check "machine_status over stdio reports the listening address" \
    "$STDIO_OUT" "listening 127.0.0.1:$PORT"

# --- TCP driver -------------------------------------------------------------
cat > "$WORK/drive.py" <<'PYEOF'
import os, socket, sys, time

port = int(os.environ["SMOKE_PORT"])
home = os.environ["SMOKE_HOME"]
token = os.environ["SMOKE_TOKEN"]
wrong = os.environ["SMOKE_WRONG"]

def connect():
    s = socket.create_connection(("127.0.0.1", port), timeout=5)
    s.settimeout(5)
    return s, s.makefile("rb")

def send(s, line):
    s.sendall(line.encode() + b"\n")

def read(f):
    try:
        data = f.readline()
    except (socket.timeout, TimeoutError):
        return "<timeout>"
    if not data:
        return "<eof>"
    return data.decode("utf-8", "replace").strip()

def auth_line(tok, rid):
    return ('{"jsonrpc":"2.0","id":%d,"method":"tether/auth",'
            '"params":{"token":"%s"}}' % (rid, tok))

# 1. Wrong token: error reply, then the connection is dropped.
s, f = connect()
send(s, auth_line(wrong, 90))
print("WRONG_REPLY " + read(f))
print("WRONG_AFTER " + read(f))
s.close()

# 2. A non-auth first line: error reply, dropped, no dispatch.
s, f = connect()
send(s, '{"jsonrpc":"2.0","id":91,"method":"initialize","params":{}}')
print("NOAUTH_REPLY " + read(f))
print("NOAUTH_AFTER " + read(f))
s.close()

# 3. Right token: auth succeeds and dispatch proceeds.
s, f = connect()
send(s, auth_line(token, 1))
print("AUTH_REPLY " + read(f))
send(s, '{"jsonrpc":"2.0","id":2,"method":"initialize","params":{"protocolVersion":"2024-11-05","capabilities":{},"clientInfo":{"name":"smoke-listener","version":"0"}}}')
print("INIT_REPLY " + read(f))
send(s, '{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"machine_status","arguments":{}}}')
print("MACHINE_REPLY " + read(f))

# 4. Gated shell_exec in ask-first: refused (the request record is
# checked by the shell side, which can read the log file).
send(s, '{"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"shell_exec","arguments":{"command":"echo tether-tailnet-ok"}}}')
print("SHELL_REPLY " + read(f))

# 5. Kill switch: engage it, then a dispatched call must close the
# connection unanswered.
open(os.path.join(home, "tether.stop"), "w").close()
send(s, '{"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"machine_status","arguments":{}}}')
print("KILL_REPLY " + read(f))
s.close()
os.remove(os.path.join(home, "tether.stop"))

# 6. Ghost reap: authenticate, then go silent past the 2 s idle
# bound this smoke sets. The server must close the session on
# its own, journal the reap, and serve the next client.
s, f = connect()
send(s, auth_line(token, 7))
print("GHOST_AUTH " + read(f))
time.sleep(3.5)
print("GHOST_AFTER " + read(f))
s.close()
s, f = connect()
send(s, auth_line(token, 8))
print("NEXT_AUTH " + read(f))
s.close()
PYEOF

OUT="$(SMOKE_PORT="$PORT" SMOKE_HOME="$HOME_L" SMOKE_TOKEN="$TOKEN" \
    SMOKE_WRONG="$WRONG" python3 "$WORK/drive.py" 2>&1)"
echo "$OUT"

check "wrong token gets an error reply" "$OUT" 'WRONG_REPLY {"jsonrpc":"2.0","id":90,"error"'
check "wrong token connection dropped" "$OUT" 'WRONG_AFTER <eof>'
check "non-auth first line gets an error reply" "$OUT" 'NOAUTH_REPLY {"jsonrpc":"2.0","id":91,"error"'
check "non-auth connection dropped" "$OUT" 'NOAUTH_AFTER <eof>'
check "right token authenticates" "$OUT" 'AUTH_REPLY {"jsonrpc":"2.0","id":1,"result":{"authenticated":true}}'
check "initialize answers after auth" "$OUT" '"name":"muse-tether"'
check "machine_status answers" "$OUT" 'MACHINE_REPLY {"jsonrpc":"2.0","id":3,"result"'
check "machine_status carries the listener line" "$OUT" 'listener:'
check "machine_status reports the fully connected peer during a tailnet call" \
    "$OUT" 'listener: fully connected 127.0.0.1'
check "gated shell_exec refused in ask-first" "$OUT" 'SHELL_REPLY {"jsonrpc":"2.0","id":4,"result"'
check "gated shell_exec is an error" "$OUT" '"isError":true'
check "gated shell_exec did not run" "$OUT" 'Permission not granted'
check "kill switch closes the connection unanswered" "$OUT" 'KILL_REPLY <eof>'
check "ghost session authenticates" "$OUT" 'GHOST_AUTH {"jsonrpc":"2.0","id":7,"result":{"authenticated":true}}'
check "silent session is reaped at the idle bound" "$OUT" 'GHOST_AFTER <eof>'
check "slot freed for the next client after a reap" "$OUT" 'NEXT_AUTH {"jsonrpc":"2.0","id":8,"result":{"authenticated":true}}'

# --- journal and request log --------------------------------------------------
if [ -f "$HOME_L/tether.journal" ]; then
    JTEXT="$(cat "$HOME_L/tether.journal")"
    check "auth failure journaled" "$JTEXT" 'auth failed'
    check "connect journaled" "$JTEXT" 'connect'
    check "disconnect journaled" "$JTEXT" 'disconnect'
    check "authenticated connect journaled" "$JTEXT" 'auth ok'
    check "reap journaled with its cause" "$JTEXT" 'session reaped'
    case "$JTEXT" in
        *"$TOKEN"*) fail "pairing token never journaled" ;;
        *) pass "pairing token never journaled" ;;
    esac
    case "$JTEXT" in
        *"$WRONG"*) fail "attempted token never journaled" ;;
        *) pass "attempted token never journaled" ;;
    esac
    # Nothing dispatched before auth is proven on the wire above:
    # the dropped connections got error replies, never a result.
else
    fail "journal file exists"
fi

if [ -f "$HOME_L/permission-requests.log" ]; then
    RTEXT="$(cat "$HOME_L/permission-requests.log")"
    check "pending request recorded" "$RTEXT" 'PENDING'
    check "pending request names the command" "$RTEXT" 'echo tether-tailnet-ok'
    # Four-field line: <ts> PENDING tailnet <subject>
    if awk -F '\t' '$2=="PENDING" && $3=="tailnet" && $4 ~ /echo tether-tailnet-ok/ {found=1} END {exit !found}' \
            "$HOME_L/permission-requests.log"; then
        pass "pending request carries origin tailnet (four-field line)"
    else
        fail "pending request carries origin tailnet (four-field line)"
    fi
else
    fail "permission-requests.log exists"
fi

echo "---"
if [ "$FAILURES" -eq 0 ]; then
    echo "SMOKE-LISTENER: all checks passed"
    exit 0
fi
echo "SMOKE-LISTENER: $FAILURES check(s) failed"
exit 1
