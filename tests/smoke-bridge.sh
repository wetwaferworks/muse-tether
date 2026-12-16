#!/bin/sh
# Muse Tether bridge smoke test (bench tooling; not part of the
# product). Per docs/CHAT-SPAN.md section 7.2, steps 1 to 6.
#
# Everything is bench-local: a bench-built tether-server with
# listen=on and MUSE_TETHER_LISTEN_ADDR=127.0.0.1 (the Phase 2
# loopback hook), the bridge with proxy=off, and a SCRIPTED Leg A
# harness (tests' own python, below) playing the chat rendezvous,
# because phase3/chatd had not landed when this crew ran. The
# harness implements section 3.3/3.4's rendezvous side: chat/auth
# first line or the connection is dropped, auth_result, ping/pong.
# The driver is tests/driver_double.c; its replies are canned and
# labeled TEST DATA in their own text.
#
# Usage: tests/smoke-bridge.sh
set -u
cd "$(dirname "$0")/.."
FAILURES=0
pass() { echo "PASS: $1"; }
fail() { echo "FAIL: $1"; FAILURES=$((FAILURES + 1)); }
check() { # check <label> <haystack> <needle>
    case "$2" in
        *"$3"*) pass "$1" ;;
        *) fail "$1 (missing: $3)" ;;
    esac
}
check_file() { # check_file <label> <file> <needle>
    if [ -f "$2" ] && grep -qF "$3" "$2"; then pass "$1"; else fail "$1 (missing in $2: $3)"; fi
}

WORK="$(mktemp -d)"
PIDS=""
cleanup() {
    for p in $PIDS; do kill "$p" 2>/dev/null; done
    sleep 0.3
    for p in $PIDS; do kill -9 "$p" 2>/dev/null; done
    rm -rf "$WORK"
}
trap cleanup EXIT

mkdir -p build
echo "== building server, bridge, shim, driver double =="
gcc -std=c17 -Wall -Wextra -O2 -o build/tether-server \
    server/main.c server/core.c server/tools.c server/filetools.c server/screen.c \
    server/systools.c server/transfer.c server/browser.c server/telemetry.c server/console.c server/tasks.c server/sha256.c server/input.c \
    server/json.c server/dispatch.c server/listener.c server/pairing.c || { fail "server builds"; echo "SMOKE-BRIDGE: aborted"; exit 1; }
./bridge/build.sh build > "$WORK/bridge-build.log" 2>&1 || { fail "bridge builds (see $WORK/bridge-build.log)"; echo "SMOKE-BRIDGE: aborted"; exit 1; }
pass "server, bridge, and shim build"
gcc -std=c17 -Wall -Wextra -O2 -o build/driver_double tests/driver_double.c \
    || { fail "driver double builds"; echo "SMOKE-BRIDGE: aborted"; exit 1; }
pass "driver double builds"

SRV_TOKEN="smoke-mcp-token-123"
CHAT_TOKEN="smoke-chat-token-456"
CHAT_WRONG="smoke-chat-WRONG-999"
PNG_B64="iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8Xw8AAwMCAO+ip1sAAAAASUVORK5CYII="
printf '%s' "$PNG_B64" | python3 -c 'import sys,base64; open(sys.argv[1],"wb").write(base64.b64decode(sys.stdin.read()))' "$WORK/expected.png"

free_port() { python3 -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1",0)); print(s.getsockname()[1]); s.close()'; }

# --- the scripted Leg A harness (the rendezvous side of chat/1) --------------
cat > "$WORK/harness.py" <<'PYEOF'
import json, os, socket, sys, time

PORT = int(os.environ["CHAT_PORT"]); TOKEN = os.environ["CHAT_TOKEN"]
OUT = os.environ["HOUT"]; SCEN = sys.argv[1]
os.makedirs(OUT, exist_ok=True)
FRAMES = os.path.join(OUT, "frames.jsonl")

def record(fr):
    with open(FRAMES, "a") as fh: fh.write(json.dumps(fr) + "\n")

def note(text):
    with open(os.path.join(OUT, "notes.txt"), "a") as fh: fh.write(text + "\n")

class Conn:
    def __init__(self, srv):
        self.c, _ = srv.accept()
        self.c.settimeout(60)
        self.f = self.c.makefile("rb")
        self.buf = []
    def send(self, obj):
        self.c.sendall((json.dumps(obj) + "\n").encode())
    def raw_send(self, line):
        self.c.sendall(line.encode() + b"\n")
    def read(self, timeout=30):
        if self.buf: return self.buf.pop(0)
        self.c.settimeout(timeout)
        line = self.f.readline()
        if not line: return {"type": "<eof>"}
        fr = json.loads(line.decode("utf-8", "replace"))
        record(fr)
        return fr
    def read_noping(self, timeout=30):
        # read a frame, answering pings, skipping pongs
        while True:
            fr = self.read(timeout)
            if fr.get("type") == "chat/ping":
                self.send({"v": 1, "type": "chat/pong"}); continue
            if fr.get("type") == "chat/pong": continue
            return fr
    def auth(self, expect_ok=True):
        line = self.f.readline()
        if not line: note("auth: eof"); return False
        fr = json.loads(line.decode("utf-8", "replace"))
        record(fr)
        if fr.get("type") != "chat/auth":
            self.raw_send('{"v":1,"type":"chat/auth_result","id":"x","ok":false,"error":"auth refused"}')
            self.c.close(); note("auth: non-auth first line dropped"); return False
        ok = expect_ok and fr.get("token") == TOKEN
        self.send({"v": 1, "type": "chat/auth_result", "id": fr.get("id", "x"), "ok": ok} | ({} if ok else {"error": "auth refused"}))
        if not ok: self.c.close()
        return ok
    def hello_up(self):
        # collect hello frames until one reports tools up (>= the Phase 2 nine plus Phase 4 additions), or timeout
        deadline = time.time() + 15; last = None
        while time.time() < deadline:
            fr = self.read_noping(15)
            if fr.get("type") == "chat/hello":
                last = fr
                if fr.get("tools", {}).get("leg") == "up" and fr.get("tools", {}).get("count") >= 19:
                    return fr
        return last
    def collect_done(self, turn_id, timeout=40):
        deadline = time.time() + timeout; seen = []
        while time.time() < deadline:
            fr = self.read_noping(timeout)
            seen.append(fr)
            if fr.get("type") == "chat/done" and fr.get("turn_id") == turn_id: return seen
            if fr.get("type") == "<eof>": return seen
        return seen
    def close(self):
        try: self.c.close()
        except Exception: pass

def listen():
    srv = socket.socket(); srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", PORT)); srv.listen(5); srv.settimeout(90)
    return srv

def wait_flag(name, timeout=40):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if os.path.exists(os.path.join(OUT, name)): return True
        time.sleep(0.1)
    return False

if SCEN == "wrong":
    srv = listen(); cn = Conn(srv)
    line = cn.f.readline()
    fr = json.loads(line.decode()) if line else {}
    record(fr)
    cn.send({"v": 1, "type": "chat/auth_result", "id": fr.get("id", "x"), "ok": False, "error": "auth refused"})
    cn.close(); note("refused wrong token"); srv.close()

elif SCEN == "nonauth":
    srv = listen(); cn = Conn(srv)
    ok = cn.auth(expect_ok=False)  # any first line that is not chat/auth is dropped
    note("nonauth handled"); srv.close()

elif SCEN == "empty":
    srv = listen(); cn = Conn(srv)
    assert cn.auth()
    hello = cn.read_noping(15); record({"hello_seen": hello})
    with open(os.path.join(OUT, "hello.json"), "w") as fh: json.dump(hello, fh)
    cn.send({"v": 1, "type": "chat/turn", "turn_id": "e-1", "session_id": "20261213-200000-empty", "text": "anyone there?"})
    cn.collect_done("e-1")
    cn.close(); srv.close()

elif SCEN == "e2e":
    srv = listen(); cn = Conn(srv)
    assert cn.auth()
    hello = cn.hello_up()
    with open(os.path.join(OUT, "hello.json"), "w") as fh: json.dump(hello, fh)
    cn.send({"v": 1, "type": "chat/peer", "app": "present"})
    cn.send({"v": 1, "type": "chat/turn", "turn_id": "t-1", "session_id": "20261213-201000-e2e", "text": "status please"})
    cn.collect_done("t-1")
    # heartbeat: wait for the bridge's ping (20 s of inactivity), pong it
    deadline = time.time() + 40; ping_seen = False
    while time.time() < deadline:
        fr = cn.read(40)
        if fr.get("type") == "chat/ping":
            cn.send({"v": 1, "type": "chat/pong"}); ping_seen = True; break
        if fr.get("type") == "<eof>": break
    note("ping_seen" if ping_seen else "ping_missing")
    cn.close()
    # redial: the bridge must reconnect and re-authenticate
    cn2 = Conn(srv)
    if cn2.auth():
        h2 = cn2.read_noping(15)
        note("redial hello type=" + str(h2.get("type")))
    cn2.close(); srv.close()

elif SCEN == "turns":
    srv = listen(); cn = Conn(srv)
    assert cn.auth()
    hello = cn.hello_up()
    with open(os.path.join(OUT, "hello.json"), "w") as fh: json.dump(hello, fh)
    sess = os.environ.get("SESS", "20261213-202000-turns")
    for tid, flag in (("g-1", "go2"), ("g-2", "go3"), ("g-3", None)):
        cn.send({"v": 1, "type": "chat/turn", "turn_id": tid, "session_id": sess, "text": "run it"})
        cn.collect_done(tid)
        note("done " + tid)
        if flag: wait_flag(flag)
    cn.close(); srv.close()

elif SCEN == "plain":
    srv = listen(); cn = Conn(srv)
    assert cn.auth()
    hello = cn.read_noping(15)
    with open(os.path.join(OUT, "hello.json"), "w") as fh: json.dump(hello, fh)
    cn.send({"v": 1, "type": "chat/turn", "turn_id": "p-1", "session_id": os.environ.get("SESS", "20261213-203000-plain"), "text": "just talk"})
    cn.collect_done("p-1")
    cn.close(); srv.close()

elif SCEN == "session":
    srv = listen(); cn = Conn(srv)
    assert cn.auth()
    cn.hello_up()
    sess = "20261213-204000-session"
    for tid in ("s-1", "s-2"):
        cn.send({"v": 1, "type": "chat/turn", "turn_id": tid, "session_id": sess, "text": "turn " + tid})
        cn.collect_done(tid)
        note("done " + tid)
    wait_flag("go3")
    cn.send({"v": 1, "type": "chat/turn", "turn_id": "s-3", "session_id": sess, "text": "turn s-3"})
    cn.collect_done("s-3")
    note("done s-3")
    cn.close(); srv.close()

elif SCEN == "stop":
    srv = listen(); cn = Conn(srv)
    assert cn.auth()
    cn.read_noping(15)
    cn.send({"v": 1, "type": "chat/turn", "turn_id": "x-1", "session_id": "20261213-205000-stop", "text": "slow turn"})
    # wait for the first chunk (the partial reply), then stop the turn
    deadline = time.time() + 20
    while time.time() < deadline:
        fr = cn.read_noping(20)
        if fr.get("type") == "chat/chunk": break
    cn.send({"v": 1, "type": "chat/stop", "turn_id": "x-1"})
    cn.collect_done("x-1")
    cn.close(); srv.close()

elif SCEN == "image":
    srv = listen(); cn = Conn(srv)
    assert cn.auth()
    cn.read_noping(15)
    img = {"name": "shot.png", "mime": "image/png", "data": os.environ["PNG_B64"]}
    cn.send({"v": 1, "type": "chat/turn", "turn_id": "i-1", "session_id": os.environ["SESS"], "text": "look at this", "images": [img]})
    cn.collect_done("i-1")
    cn.close(); srv.close()
PYEOF

# --- server / bridge starters -------------------------------------------------
SRV_PID=""; BR_PID=""; H_PID=""
start_server() { # $1 = permission mode
    S_HOME="$WORK/srvhome-$2"; mkdir -p "$S_HOME"
    S_PORT="$(free_port)"
    printf 'listen=on\nlisten_port=%s\npairing_token=%s\n' "$S_PORT" "$SRV_TOKEN" > "$S_HOME/tether.conf"
    FIFO="$WORK/fifo-$2"; mkfifo "$FIFO"
    MUSE_TETHER_HOME="$S_HOME" MUSE_TETHER_LISTEN_ADDR=127.0.0.1 \
    MUSE_TETHER_PERMISSION_MODE="$1" \
        ./build/tether-server < "$FIFO" > "$WORK/server-$2.log" 2>&1 &
    SRV_PID=$!; PIDS="$PIDS $SRV_PID"
    exec 8>"$FIFO"
    i=0
    while [ $i -lt 50 ]; do
        [ -f "$S_HOME/tether.journal" ] && grep -q listening "$S_HOME/tether.journal" && break
        sleep 0.1; i=$((i + 1))
    done
}
stop_server() {
    exec 8>&- 2>/dev/null
    [ -n "$SRV_PID" ] && kill "$SRV_PID" 2>/dev/null
    SRV_PID=""
}
write_bridge_conf() { # $1 = home dir, $2 = chat token, $3 = driver args, $4 = mode, $5 = class, $6 = driver cmd (may be empty)
    mkdir -p "$1"
    {
        echo "endpoint_id=bench"
        echo "server_host=127.0.0.1"; echo "server_port=$S_PORT"; echo "server_token=$SRV_TOKEN"
        echo "chat_host=127.0.0.1"; echo "chat_port=$C_PORT"; echo "chat_token=$2"
        echo "proxy=off"
        [ -n "$6" ] && echo "driver_command=$6"
        echo "driver_args=$3"
        echo "driver_mode=$4"
        echo "driver_class=$5"
        echo "mcp_shim_path=$PWD/build/tether-mcp-shim"
    } > "$1/bridge.conf"
}
start_bridge() { # $1 = home
    MUSE_TETHER_BRIDGE_HOME="$1" ./build/tether-bridge > "$WORK/bridge-$(basename "$1").log" 2>&1 &
    BR_PID=$!; PIDS="$PIDS $BR_PID"
}
stop_bridge() {
    [ -n "$BR_PID" ] && kill "$BR_PID" 2>/dev/null
    [ -n "$BR_PID" ] && wait "$BR_PID" 2>/dev/null
    BR_PID=""
}
start_harness() { # $1 = scenario, $2 = outdir
    mkdir -p "$2"
    HOUT="$2" CHAT_PORT="$C_PORT" CHAT_TOKEN="$CHAT_TOKEN" PNG_B64="$PNG_B64" \
    SESS="${SESS:-}" python3 "$WORK/harness.py" "$1" > "$2/harness.log" 2>&1 &
    H_PID=$!; PIDS="$PIDS $H_PID"
}
wait_harness() { [ -n "$H_PID" ] && wait "$H_PID" 2>/dev/null; H_PID=""; }

# === Phase: server up (ask-first) =============================================
start_server ask-first a
check_file "step 1: server listener journals listening" "$S_HOME/tether.journal" "listening"

# === Step 2a: wrong chat token refused, journaled without the value ===========
C_PORT="$(free_port)"
BH="$WORK/br-wrong"; write_bridge_conf "$BH" "$CHAT_WRONG" "--mode plain" oneshot plain "$PWD/build/driver_double"
start_harness wrong "$WORK/h-wrong"
start_bridge "$BH"
wait_harness
sleep 1
stop_bridge
check_file "step 2: wrong chat token refused in the bridge journal" "$BH/bridge.journal" "leg B auth refused"
if grep -qF "$CHAT_WRONG" "$BH/bridge.journal"; then fail "step 2: attempted chat token never journaled"; else pass "step 2: attempted chat token never journaled"; fi

# === Step 2b: a non-auth first line is dropped by the rendezvous ==============
start_harness nonauth "$WORK/h-nonauth"
NONAUTH_OUT="$(python3 - "$C_PORT" <<'PYEOF'
import socket, sys, time
s = None
for _ in range(50):
    try:
        s = socket.create_connection(("127.0.0.1", int(sys.argv[1])), timeout=10)
        break
    except OSError:
        time.sleep(0.1)
if s is None:
    print("REPLY <connect failed>")
    print("AFTER <connect failed>")
    sys.exit(0)
s.sendall(b'{"v":1,"type":"chat/turn","turn_id":"z"}\n')
data = s.recv(4096)
print("REPLY", data.decode("utf-8", "replace").strip())
try:
    more = s.recv(4096)
    print("AFTER", more.decode("utf-8", "replace").strip() if more else "<eof>")
except Exception:
    print("AFTER <eof>")
PYEOF
)"
wait_harness
check "step 2: non-auth first line gets an auth refusal" "$NONAUTH_OUT" '"ok":false'
check "step 2: non-auth connection is dropped after the refusal" "$NONAUTH_OUT" "AFTER <eof>"
check_file "step 2: scripted rendezvous dropped the non-auth first line" "$WORK/h-nonauth/notes.txt" "non-auth first line dropped"

# === Step 2c: hello truthfulness with an empty driver seat ====================
C_PORT="$(free_port)"
BH="$WORK/br-empty"; write_bridge_conf "$BH" "$CHAT_TOKEN" "" oneshot plain ""
start_harness empty "$WORK/h-empty"
start_bridge "$BH"
wait_harness
stop_bridge
check_file "step 2: empty seat hello says driver not configured" "$WORK/h-empty/hello.json" '"configured": false'
check_file "step 2: empty seat turn completes with the empty-seat error" "$WORK/h-empty/frames.jsonl" 'no agent driver is configured on the bench'
check_file "step 2: empty seat turn_ack says driver empty" "$WORK/h-empty/frames.jsonl" '"driver": "empty"'

# === Steps 1 + 3: Leg C cache and the end-to-end tool turn ====================
C_PORT="$(free_port)"
BH="$WORK/br-e2e"; write_bridge_conf "$BH" "$CHAT_TOKEN" "--mode tool" oneshot btp "$PWD/build/driver_double"
start_harness e2e "$WORK/h-e2e"
start_bridge "$BH"
wait_harness
stop_bridge
check_file "step 1: Leg C auth and initialize completed (journal)" "$BH/bridge.journal" "leg C auth ok"
check_file "step 1: tools/list cache holds the server's tools, the Phase 2 nine first" "$BH/bridge.journal" \
    "tools=shell_exec,repo_status,machine_status,read_journal,list_dir,read_file,write_file,run_build,capture_screen"
python3 -c "import json; d=json.load(open('$WORK/h-e2e/hello.json')); assert d['tools']['leg']=='up' and d['tools']['count']>=19, d" \
    && pass "step 3: hello reports tools up with the server's full count" \
    || fail "step 3: hello reports tools up with the server's full count"
F="$WORK/h-e2e/frames.jsonl"
check_file "step 3: frame sequence has turn_ack" "$F" '"type": "chat/turn_ack"'
check_file "step 3: frame sequence has tool_call before the result" "$F" '"type": "chat/tool_call"'
check_file "step 3: frame sequence has tool_result" "$F" '"type": "chat/tool_result"'
check_file "step 3: frame sequence has chunks" "$F" '"type": "chat/chunk"'
check_file "step 3: frame sequence ends with done ok" "$F" '"state": "ok"'
# order: ack < tool_call < tool_result < done, by line number
ORDER="$(python3 - "$F" <<'EOF'
import json, sys
want = ["chat/turn_ack", "chat/tool_call", "chat/tool_result", "chat/chunk", "chat/done"]
pos = {}
for i, line in enumerate(open(sys.argv[1])):
    t = json.loads(line).get("type")
    if t in want and t not in pos: pos[t] = i
print("ordered" if all(t in pos for t in want) and [pos[t] for t in want] == sorted(pos[t] for t in want) else "unordered %s" % pos)
EOF
)"
check "step 3: frames arrive in order ack, tool_call, tool_result, chunk, done" "$ORDER" "ordered"
check_file "step 3: server journal shows machine_status with origin tailnet" "$S_HOME/tether.journal" "machine_status"
grep -q "machine_status.*\[tailnet\]" "$S_HOME/tether.journal" && pass "step 3: server journal line carries [tailnet]" || fail "step 3: server journal line carries [tailnet]"
check_file "step 3: bridge journal has the turn line" "$BH/bridge.journal" "turn end session=20261213-201000-e2e"
check_file "step 3: bridge journal has the tool line" "$BH/bridge.journal" "tool call tool=machine_status"
CONV="$BH/chat-sessions/20261213-201000-e2e.jsonl"
check_file "step 3: conversation journal has the user turn" "$CONV" '"role":"user"'
check_file "step 3: conversation journal has the tool turn" "$CONV" '"role":"tool"'
check_file "step 3: conversation journal has the assistant turn" "$CONV" '"role":"assistant"'
LINES="$(wc -l < "$CONV")"
[ "$LINES" -eq 3 ] && pass "step 3: conversation journal appended exactly three turns" || fail "step 3: conversation journal appended exactly three turns (got $LINES)"
check_file "step 2: heartbeat ping arrived from the bridge" "$WORK/h-e2e/notes.txt" "ping_seen"
check_file "step 2: bridge redialed and re-authenticated after the drop" "$WORK/h-e2e/notes.txt" "redial hello type=chat/hello"

# === Step 4: gates =============================================================
C_PORT="$(free_port)"
BH="$WORK/br-gates"; write_bridge_conf "$BH" "$CHAT_TOKEN" "--mode shell" oneshot btp "$PWD/build/driver_double"
SESS="20261213-202000-gates"
start_harness turns "$WORK/h-gates"
start_bridge "$BH"
# turn g-1 runs with no grants: refused. Wait for its done, then grant.
i=0; while [ $i -lt 100 ]; do grep -q "done g-1" "$WORK/h-gates/notes.txt" 2>/dev/null && break; sleep 0.2; i=$((i + 1)); done
printf 'echo tether-gate-ok\n' > "$S_HOME/grants.txt"
touch "$WORK/h-gates/go2"
# turn g-2 runs with the grant: succeeds. Then the kill switch for g-3.
i=0; while [ $i -lt 100 ]; do grep -q "done g-2" "$WORK/h-gates/notes.txt" 2>/dev/null && break; sleep 0.2; i=$((i + 1)); done
: > "$S_HOME/tether.stop"
touch "$WORK/h-gates/go3"
wait_harness
stop_bridge
F="$WORK/h-gates/frames.jsonl"
check_file "step 4: the refusal reaches the driver as is_error with the server's text" "$F" "Permission not granted"
grep -q "shell_exec is_error=true" "$F" && pass "step 4: driver saw the refusal as an error result" || fail "step 4: driver saw the refusal as an error result"
if [ -f "$S_HOME/permission-requests.log" ]; then
    if awk -F '\t' '$2=="PENDING" && $3=="tailnet" && $4 ~ /echo tether-gate-ok/ {found=1} END {exit !found}' "$S_HOME/permission-requests.log"; then
        pass "step 4: request recorded as a four-field tailnet line"
    else
        fail "step 4: request recorded as a four-field tailnet line"
    fi
else
    fail "step 4: permission-requests.log exists"
fi
SRELAYS="$(grep -c "shell_exec" "$S_HOME/tether.journal")"
[ "$SRELAYS" -eq 2 ] && pass "step 4: no bridge retry on refusal (the server journaled exactly two shell_exec dispatches: the refused call once, the granted call once)" || fail "step 4: no bridge retry on refusal (server journal shell_exec lines: $SRELAYS, expected 2)"
grep -q "shell_exec is_error=false" "$F" && grep -q "tether-gate-ok" "$F" && pass "step 4: with the grant added, the same call succeeds" || fail "step 4: with the grant added, the same call succeeds"
check_file "step 4: kill-switch call is answered with the plain down text, not a fabricated result" "$F" "the Tether tool connection is down"
check_file "step 4: bridge journal reports Leg C down at the kill switch" "$BH/bridge.journal" "leg C down during tool call"

# tool-less chat still completes while tether.stop is engaged
C_PORT="$(free_port)"
BH2="$WORK/br-toolless"; write_bridge_conf "$BH2" "$CHAT_TOKEN" "--mode plain" oneshot plain "$PWD/build/driver_double"
SESS="20261213-203000-toolless"
start_harness plain "$WORK/h-toolless"
start_bridge "$BH2"
wait_harness
stop_bridge
check_file "step 4: plain turn completes tool-less while the tool leg is down" "$WORK/h-toolless/frames.jsonl" '"state": "ok"'
check_file "step 4: the tool-less hello states tools down" "$WORK/h-toolless/hello.json" '"leg": "down"'
rm -f "$S_HOME/tether.stop"
stop_server

# === Step 5: session continuity =================================================
start_server always-allow b
C_PORT="$(free_port)"
BH="$WORK/br-session"; write_bridge_conf "$BH" "$CHAT_TOKEN" "--mode session" session btp "$PWD/build/driver_double"
start_harness session "$WORK/h-session"
start_bridge "$BH"
i=0; while [ $i -lt 100 ]; do grep -q "done s-2" "$WORK/h-session/notes.txt" 2>/dev/null && break; sleep 0.2; i=$((i + 1)); done
# kill the session driver between turns: its pid is in the replies
DPID="$(grep -o 'pid=[0-9]*' "$WORK/h-session/frames.jsonl" | head -1 | cut -d= -f2)"
[ -n "$DPID" ] && kill "$DPID" 2>/dev/null
touch "$WORK/h-session/go3"
wait_harness
F="$WORK/h-session/frames.jsonl"
PID1="$(grep -o 'session reply count=1 pid=[0-9]*' "$F" | head -1 | grep -o '[0-9]*$')"
PID2="$(grep -o 'session reply count=2 pid=[0-9]*' "$F" | head -1 | grep -o '[0-9]*$')"
[ -n "$PID1" ] && [ "$PID1" = "$PID2" ] && pass "step 5: two turns on one session share one driver process (pid $PID1)" || fail "step 5: two turns on one session share one driver process (pids: $PID1 / $PID2)"
PID3="$(grep -o 'session reply count=1 pid=[0-9]*' "$F" | tail -1 | grep -o '[0-9]*$')"
# the respawned process restarts its count at 1 with a new pid
grep -q "respawned and the journal transcript was replayed" "$F" && pass "step 5: the respawn is announced as an activity note" || fail "step 5: the respawn is announced as an activity note"
check_file "step 5: the respawned driver sees the seed header as its first line" "$F" "firstline: Muse Tether bench endpoint"
[ -n "$PID3" ] && [ "$PID3" != "$PID1" ] && pass "step 5: the third turn ran on a respawned process (pid $PID3)" || fail "step 5: the third turn ran on a respawned process"
stop_bridge

# stop: a slow plain driver, chat/stop mid-turn
C_PORT="$(free_port)"
BH="$WORK/br-stop"; write_bridge_conf "$BH" "$CHAT_TOKEN" "--mode slow" oneshot plain "$PWD/build/driver_double"
export DOUBLE_PIDFILE="$WORK/slow.pid"
BEFORE="$(pgrep -fc driver_double || true)"
start_harness stop "$WORK/h-stop"
start_bridge "$BH"
wait_harness
stop_bridge
unset DOUBLE_PIDFILE
check_file "step 5: stop yields done/stopped" "$WORK/h-stop/frames.jsonl" '"state": "stopped"'
check_file "step 5: the partial reply is kept in done/stopped" "$WORK/h-stop/frames.jsonl" "TEST DATA partial slow reply"
sleep 0.5
AFTER="$(pgrep -fc driver_double || true)"
[ "$AFTER" -le "$BEFORE" ] && pass "step 5: no orphan driver process after stop ($BEFORE before, $AFTER after)" || fail "step 5: no orphan driver process after stop ($BEFORE before, $AFTER after)"
stop_server

# === Step 6: images ==============================================================
start_server always-allow c
C_PORT="$(free_port)"
BH="$WORK/br-img-plain"; write_bridge_conf "$BH" "$CHAT_TOKEN" "--mode plain" oneshot plain "$PWD/build/driver_double"
SESS="20261213-206000-imgplain"
start_harness image "$WORK/h-img-plain"
start_bridge "$BH"
wait_harness
stop_bridge
INBOX="$BH/chat-sessions/20261213-206000-imgplain.img0.png"
if [ -f "$INBOX" ] && cmp -s "$INBOX" "$WORK/expected.png"; then pass "step 6: inbox image bytes match what the app sent"; else fail "step 6: inbox image bytes match what the app sent"; fi
check_file "step 6: the plain double received the [attached images] listing" "$WORK/h-img-plain/frames.jsonl" "[attached images]"
check_file "step 6: plain done carries images_delivered stdin" "$WORK/h-img-plain/frames.jsonl" '"images_delivered": "stdin"'

C_PORT="$(free_port)"
BH="$WORK/br-img-btp"; write_bridge_conf "$BH" "$CHAT_TOKEN" "--mode images-btp" oneshot btp "$PWD/build/driver_double"
SESS="20261213-206500-imgbtp"
start_harness image "$WORK/h-img-btp"
start_bridge "$BH"
wait_harness
stop_bridge
check_file "step 6: the btp double received the image block" "$WORK/h-img-btp/frames.jsonl" "btp image block name=shot.png"
check_file "step 6: btp done carries images_delivered blocks" "$WORK/h-img-btp/frames.jsonl" '"images_delivered": "blocks"'
stop_server

echo "---"
if [ "$FAILURES" -eq 0 ]; then
    echo "SMOKE-BRIDGE: all checks passed"
    exit 0
fi
echo "SMOKE-BRIDGE: $FAILURES check(s) failed"
exit 1
