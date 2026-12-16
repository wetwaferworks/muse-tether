#!/bin/sh
# smoke-pairing.sh - end-to-end smoke test for the short-code
# pairing flow (pairing-ease) against a real tether-server on
# loopback.
#
# Usage: tests/smoke-pairing.sh [path-to-tether-server]
#
# Builds a throwaway MUSE_TETHER_HOME with a conf pairing
# token, starts the server with the loopback test hook, and
# drives it over TCP with python3:
#   1. happy path: tether/pair, the code arrives as a
#      notification, the request file names the code and the
#      peer, an approve decision delivers a credential, and
#      initialize answers on the same connection;
#   2. the minted credential authenticates a fresh connection;
#   3. the legacy conf-token auth still works;
#   4. a denial ends the connection with an error;
#   5. three wrong-code approvals lock the pairing out;
#   6. a second server run with a 2 second TTL proves expiry
#      fails closed.
# Afterwards the journal is grepped: no code and no credential
# may appear in it, and the short-code path must be recorded.
#
# Prints PASS:/FAIL: lines; exit status is the verdict.

set -u
SERVER="${1:-./build/tether-server}"
WORK="$(mktemp -d /tmp/tether-pairing-smoke.XXXXXX)"
SRV_PID=""
trap 'if [ -n "$SRV_PID" ]; then kill "$SRV_PID" 2>/dev/null; fi; rm -rf "$WORK"' EXIT

if [ ! -x "$SERVER" ]; then
    echo "FAIL: server binary not found: $SERVER"
    exit 1
fi
if ! command -v python3 >/dev/null 2>&1; then
    echo "FAIL: python3 is required for the pairing smoke driver"
    exit 1
fi

HOME_DIR="$WORK/home"
mkdir -p "$HOME_DIR/files"
cat > "$HOME_DIR/tether.conf" <<EOF
# smoke fixture
pairing_token=pairsmoketoken0123456789abcdef
listen=on
file_root=$HOME_DIR/files
permission_mode=ask-first
EOF

FIFO="$WORK/fifo"
mkfifo "$FIFO"

start_server() {
    # The TTL hook for run 2 arrives through the environment.
    # The listener announces itself in the journal, not on
    # stdout (the smoke-listener.sh convention).
    : > "$WORK/server.out"
    MUSE_TETHER_HOME="$HOME_DIR" MUSE_TETHER_LISTEN_ADDR=127.0.0.1 \
        "$SERVER" < "$FIFO" > "$WORK/server.out" 2>&1 &
    SRV_PID=$!
    i=0
    while [ $i -lt 100 ]; do
        if grep -q "listening" "$HOME_DIR/tether.journal" 2>/dev/null; then
            return 0
        fi
        if ! kill -0 "$SRV_PID" 2>/dev/null; then
            echo "FAIL: server exited during startup"
            cat "$WORK/server.out"
            return 1
        fi
        i=$((i + 1))
        sleep 0.1
    done
    echo "FAIL: server did not start listening in time"
    cat "$WORK/server.out"
    return 1
}

stop_server() {
    kill "$SRV_PID" 2>/dev/null
    wait "$SRV_PID" 2>/dev/null
}

# Hold the FIFO open for the whole script so the server's
# stdin never sees EOF between runs.
exec 9<>"$FIFO"

DRIVER="$WORK/driver.py"
cat > "$DRIVER" <<'PYEOF'
import json
import os
import socket
import sys
import time

ADDR = ("127.0.0.1", 8737)
HOME = sys.argv[1]
SECRETS = sys.argv[2]
failures = []


def check(cond, name):
    print(("PASS: " if cond else "FAIL: ") + name, flush=True)
    if not cond:
        failures.append(name)


def note_secret(value):
    with open(SECRETS, "a") as f:
        f.write(value + "\n")


class Conn(object):
    def __init__(self):
        self.s = socket.create_connection(ADDR, timeout=15)
        self.buf = b""

    def send(self, obj):
        self.s.sendall((json.dumps(obj) + "\n").encode())

    def readline(self, timeout=15):
        self.s.settimeout(timeout)
        while b"\n" not in self.buf:
            chunk = self.s.recv(65536)
            if not chunk:
                raise EOFError("connection closed by the server")
            self.buf += chunk
        line, self.buf = self.buf.split(b"\n", 1)
        return json.loads(line.decode())

    def close(self):
        try:
            self.s.close()
        except Exception:
            pass


def pair_handshake(label):
    """Send tether/pair; return (conn, code) from the code
    notification that must arrive first."""
    c = Conn()
    c.send({"jsonrpc": "2.0", "id": 1, "method": "tether/pair",
            "params": {"client": label}})
    msg = c.readline()
    code = None
    if msg.get("method") == "tether/pair/code":
        code = msg.get("params", {}).get("code")
    return c, code


def write_decision(decision, code):
    with open(os.path.join(HOME, "pairing-decision.txt"), "w") as f:
        f.write("decision=%s\ncode=%s\n" % (decision, code))


def wait_decision_consumed(timeout=10):
    path = os.path.join(HOME, "pairing-decision.txt")
    deadline = time.time() + timeout
    while time.time() < deadline:
        if not os.path.exists(path):
            return True
        time.sleep(0.05)
    return False


def auth_works(c, token):
    """tether/auth answers with its own response
    ({"authenticated":true}); consume it before dispatch."""
    c.send({"jsonrpc": "2.0", "id": 1, "method": "tether/auth",
            "params": {"token": token}})
    resp = c.readline()
    return resp.get("result", {}).get("authenticated") is True


def initialize_works(c, idv=2):
    c.send({"jsonrpc": "2.0", "id": idv, "method": "initialize",
            "params": {"protocolVersion": "2024-11-05",
                       "capabilities": {},
                       "clientInfo": {"name": "smoke-pairing",
                                      "version": "0"}}})
    resp = c.readline()
    return "result" in resp and "serverInfo" in resp["result"]


def main():
    # 1. Happy path.
    c, code = pair_handshake("smoke driver")
    check(code is not None and len(code) == 6 and code.isdigit(),
          "the code arrives as a notification, six digits")
    if code:
        note_secret(code)
        req_path = os.path.join(HOME, "pairing-request.txt")
        req = ""
        if os.path.exists(req_path):
            with open(req_path) as f:
                req = f.read()
        check(("code=" + code) in req,
              "the request file names the code for the app card")
        check("peer=127.0.0.1" in req,
              "the request file names the peer address")
        write_decision("approve", code)
        resp = c.readline()
        result = resp.get("result", {})
        cred = result.get("credential", "")
        check(result.get("paired") is True and len(cred) == 32
              and all(ch in "0123456789abcdef" for ch in cred),
              "approval delivers a 32 hex character credential")
        if cred:
            note_secret(cred)
        check(result.get("path") == "short-code",
              "the pair response names the short-code path")
        check(initialize_works(c),
              "initialize answers on the paired connection")
        c.close()

        # 2. The minted credential authenticates on its own.
        c2 = Conn()
        check(auth_works(c2, cred) and initialize_works(c2, 2),
              "the paired credential authenticates a new connection")
        c2.close()

    # 3. Legacy conf-token auth.
    c3 = Conn()
    check(auth_works(c3, "pairsmoketoken0123456789abcdef")
          and initialize_works(c3, 2),
          "the legacy conf token still authenticates")
    c3.close()

    # 4. Denial fails closed.
    c4, code4 = pair_handshake("smoke driver")
    check(code4 is not None, "denial run: a code is issued")
    if code4:
        note_secret(code4)
        write_decision("deny", code4)
        resp = c4.readline()
        check("error" in resp, "a denial answers with an error")
        try:
            c4.readline(timeout=3)
            closed = False
        except (EOFError, socket.timeout, ConnectionResetError):
            closed = True
        check(closed, "a denial closes the connection")
        c4.close()

    # 5. Wrong-code lockout after three attempts.
    c5, code5 = pair_handshake("smoke driver")
    check(code5 is not None, "lockout run: a code is issued")
    if code5:
        note_secret(code5)
        wrong = "000000" if code5 != "000000" else "999999"
        consumed_all = True
        for _ in range(3):
            write_decision("approve", wrong)
            if not wait_decision_consumed():
                consumed_all = False
                break
        check(consumed_all,
              "each wrong-code decision is consumed by the server")
        resp = c5.readline()
        err = resp.get("error", {})
        check(err.get("code") == -32004,
              "the third wrong code locks the pairing out")
        c5.close()

    print("driver done: %d failure(s)" % len(failures))
    return 1 if failures else 0


sys.exit(main())
PYEOF

# ---- run 1: the main scenarios ----
if ! start_server; then
    exit 1
fi
if python3 "$DRIVER" "$HOME_DIR" "$WORK/secrets.txt"; then
    echo "PASS: pairing driver scenarios"
else
    echo "FAIL: pairing driver scenarios (see above)"
    stop_server
    exit 1
fi
stop_server

# ---- run 2: expiry with a 2 second TTL ----
EXPIRY="$WORK/expiry.py"
cat > "$EXPIRY" <<'PYEOF'
import json
import socket
import sys
import time

s = socket.create_connection(("127.0.0.1", 8737), timeout=15)
s.sendall(b'{"jsonrpc":"2.0","id":1,"method":"tether/pair",'
          b'"params":{"client":"smoke expiry"}}\n')
buf = b""


def readline(timeout=15):
    global buf
    s.settimeout(timeout)
    while b"\n" not in buf:
        chunk = s.recv(65536)
        if not chunk:
            raise EOFError("connection closed")
        buf += chunk
    line, buf = buf.split(b"\n", 1)
    return json.loads(line.decode())


ok = True
msg = readline()
if msg.get("method") != "tether/pair/code":
    print("FAIL: expiry run: no code notification")
    ok = False
else:
    code = msg["params"]["code"]
    with open(sys.argv[1], "a") as f:
        f.write(code + "\n")
    time.sleep(3.5)
    resp = readline()
    err = resp.get("error", {})
    if err.get("code") == -32003:
        print("PASS: an expired code fails closed")
    else:
        print("FAIL: an expired code fails closed (got %r)" % (resp,))
        ok = False
sys.exit(0 if ok else 1)
PYEOF

export MUSE_TETHER_PAIR_TTL_SECONDS=2
if ! start_server; then
    unset MUSE_TETHER_PAIR_TTL_SECONDS
    exit 1
fi
EXP_OK=1
python3 "$EXPIRY" "$WORK/secrets.txt" || EXP_OK=0
stop_server
unset MUSE_TETHER_PAIR_TTL_SECONDS
if [ "$EXP_OK" != 1 ]; then
    echo "FAIL: pairing expiry scenario"
    exit 1
fi

# ---- the journal holds no secrets, and names the path ----
JOURNAL="$HOME_DIR/tether.journal"
if [ ! -f "$JOURNAL" ]; then
    echo "FAIL: no journal was written"
    exit 1
fi
LEAK=0
while IFS= read -r secret; do
    [ -n "$secret" ] || continue
    if grep -qF "$secret" "$JOURNAL"; then
        echo "FAIL: a code or credential value reached the journal"
        LEAK=1
    fi
done < "$WORK/secrets.txt"
if [ "$LEAK" = 0 ]; then
    echo "PASS: the journal holds no code or credential value"
else
    exit 1
fi
if grep -q "short-code pairing" "$JOURNAL"; then
    echo "PASS: the journal records the short-code path"
else
    echo "FAIL: the journal does not record the short-code path"
    exit 1
fi
if grep -q "pair approved" "$JOURNAL"; then
    echo "PASS: the journal records the approval"
else
    echo "FAIL: the journal does not record the approval"
    exit 1
fi
if grep -q "pair locked out" "$JOURNAL"; then
    echo "PASS: the journal records the lockout"
else
    echo "FAIL: the journal does not record the lockout"
    exit 1
fi

echo "smoke-pairing: all scenarios passed"
exit 0
