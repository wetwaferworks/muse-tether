#!/bin/sh
# Muse Tether Phase 3: the FULL-SPAN loopback smoke
# (coordinator's integration verification, CHAT-SPAN section 9).
#
# Every real component in one run, over loopback test hooks:
#   a Leg A harness (python, playing the app's side of stdio)
#     -> the real tether-chatd (MUSE_TETHER_CHATD_ADDR hook)
#     -> the real tether-bridge (chat_host 127.0.0.1, proxy=off)
#     -> the scripted driver double (btp, --mode tool)
#     -> the bridge's MCP client leg
#     -> a bench-local tether-server (listener on the
#        MUSE_TETHER_LISTEN_ADDR hook, always-allow: JD's own
#        install posture, plan section 18; the ask-first gate
#        path is smoke-bridge step 4's ground).
# One full turn crosses all four components: turn_ack, a real
# gated machine_status call on the server, its tool_result, the
# double's reply chunks, and exactly one chat/done. The chatd
# status frame must carry the driver mode/class and tool count
# the coordinator's relay added (CHAT-SPAN 4.4 state 8).
#
# This closes the bridge verification's named gap (its Leg A
# peer was a scripted harness). It proves nothing about the
# real tailnet path or a production driver (CHAT-SPAN 8).
set -u
cd "$(dirname "$0")/.."
WORK="$(mktemp -d)"
PIDS=""
FAILURES=0
pass() { echo "PASS: $1"; }
fail() { echo "FAIL: $1"; FAILURES=$((FAILURES + 1)); }
check() { if [ "$2" -eq 0 ]; then pass "$1"; else fail "$1"; fi }
cleanup() {
    for p in $PIDS; do kill "$p" 2>/dev/null; done
    if [ "$FAILURES" -eq 0 ]; then rm -rf "$WORK"; else echo "kept: $WORK"; fi
}
trap cleanup EXIT

mkdir -p build
gcc -std=c17 -Wall -Wextra -O2 -o build/tether-server \
    server/main.c server/core.c server/tools.c server/filetools.c server/screen.c \
    server/systools.c server/transfer.c server/browser.c server/telemetry.c server/console.c server/tasks.c server/sha256.c server/input.c \
    server/json.c server/dispatch.c server/listener.c server/pairing.c 2>"$WORK/server-build.log" \
    || { fail "server builds"; echo "SMOKE-SPAN: aborted"; exit 1; }
gcc -std=c17 -Wall -Wextra -O2 -o build/tether-chatd \
    server/chatd_main.c server/chatd.c server/core.c server/json.c -lpthread \
    2>"$WORK/chatd-build.log" \
    || { fail "chatd builds"; echo "SMOKE-SPAN: aborted"; exit 1; }
./bridge/build.sh build > "$WORK/bridge-build.log" 2>&1 \
    || { fail "bridge builds"; echo "SMOKE-SPAN: aborted"; exit 1; }
gcc -std=c17 -Wall -Wextra -O2 -o build/driver_double tests/driver_double.c \
    || { fail "driver double builds"; echo "SMOKE-SPAN: aborted"; exit 1; }
pass "server, chatd, bridge, and driver double build"

SRV_TOKEN="smoke-server-token-span-001"
CHAT_TOKEN="smoke-chat-token-span-002"
free_port() { python3 -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1",0)); print(s.getsockname()[1]); s.close()'; }
S_PORT="$(free_port)"
C_PORT="$(free_port)"
export SPAN_S_PORT="$S_PORT" SPAN_C_PORT="$C_PORT" \
       SPAN_CHAT_TOKEN="$CHAT_TOKEN" SPAN_WORK="$WORK"

# --- the bench-local tether server (Leg C target) ----------------
S_HOME="$WORK/srvhome"; mkdir -p "$S_HOME"
printf 'listen=on\nlisten_port=%s\npairing_token=%s\n' "$S_PORT" "$SRV_TOKEN" \
    > "$S_HOME/tether.conf"
FIFO="$WORK/srv-fifo"; mkfifo "$FIFO"
MUSE_TETHER_HOME="$S_HOME" MUSE_TETHER_LISTEN_ADDR=127.0.0.1 \
MUSE_TETHER_PERMISSION_MODE=always-allow \
    ./build/tether-server < "$FIFO" > "$WORK/server.log" 2>&1 &
SRV_PID=$!; PIDS="$PIDS $SRV_PID"
exec 8>"$FIFO"
i=0
while [ $i -lt 50 ]; do
    [ -f "$S_HOME/tether.journal" ] && grep -q listening "$S_HOME/tether.journal" && break
    sleep 0.1; i=$((i + 1))
done
grep -q listening "$S_HOME/tether.journal" 2>/dev/null
check "server listener up on its loopback hook" $?

# --- the chatd home (Leg A endpoint + the chat token file) -------
D_HOME="$WORK/chatdhome"; mkdir -p "$D_HOME"
printf '%s\n' "$CHAT_TOKEN" > "$D_HOME/chat-token.txt"

# --- the bridge (Legs B, C, D/E) ----------------------------------
B_HOME="$WORK/bridgehome"; mkdir -p "$B_HOME"
{
    echo "endpoint_id=bench"
    echo "server_host=127.0.0.1"; echo "server_port=$S_PORT"; echo "server_token=$SRV_TOKEN"
    echo "chat_host=127.0.0.1"; echo "chat_port=$C_PORT"; echo "chat_token=$CHAT_TOKEN"
    echo "proxy=off"
    echo "driver_command=$PWD/build/driver_double"
    echo "driver_args=--mode tool"
    echo "driver_mode=oneshot"
    echo "driver_class=btp"
} > "$B_HOME/bridge.conf"
MUSE_TETHER_BRIDGE_HOME="$B_HOME" ./build/tether-bridge \
    > "$WORK/bridge.log" 2>&1 &
BR_PID=$!; PIDS="$PIDS $BR_PID"

# --- the Leg A harness: the app side of the span ------------------
SPAN_CHATD_HOME="$D_HOME" python3 - <<'PYEOF'
import json, os, queue, subprocess, sys, threading, time

env = dict(os.environ)
env["MUSE_TETHER_HOME"] = os.environ["SPAN_CHATD_HOME"]
env["MUSE_TETHER_CHATD_ADDR"] = "127.0.0.1"
proc = subprocess.Popen(["./build/tether-chatd"], stdin=subprocess.PIPE,
                        stdout=subprocess.PIPE, env=env)
q = queue.Queue()
def reader():
    for line in proc.stdout:
        try: q.put(json.loads(line))
        except Exception: pass
threading.Thread(target=reader, daemon=True).start()

def send(obj):
    proc.stdin.write((json.dumps(obj) + "\n").encode())
    proc.stdin.flush()

def wait_for(pred, timeout=30):
    got = []
    end = time.time() + timeout
    while time.time() < end:
        try: fr = q.get(timeout=max(0.1, end - time.time()))
        except queue.Empty: break
        got.append(fr)
        if pred(fr): return fr, got
    return None, got

fails = []
def expect(cond, label):
    print(("PASS: " if cond else "FAIL: ") + label)
    if not cond: fails.append(label)

send({"v": 1, "type": "chat/config",
      "chat_port": int(os.environ["SPAN_C_PORT"])})
send({"v": 1, "type": "chat/hello"})

ready, _ = wait_for(lambda f: f.get("type") == "chat/status"
                    and f.get("bridge") == "connected"
                    and f.get("tools_count") is not None)
expect(ready is not None, "chatd reports the bridge connected")
if ready:
    expect(ready.get("driver_mode") == "oneshot",
           "status carries the driver mode (coordinator relay)")
    expect(ready.get("driver_class") == "btp",
           "status carries the driver class (coordinator relay)")
    expect(isinstance(ready.get("tools_count"), int)
           and ready["tools_count"] >= 9,
           "status carries the tool count (%s)"
           % ready.get("tools_count"))

send({"v": 1, "type": "chat/turn", "turn_id": "span-1",
      "session_id": "span-session", "text": "span check"})
done, frames = wait_for(lambda f: f.get("type") == "chat/done"
                        and f.get("turn_id") == "span-1", 60)
types = [f.get("type") for f in frames]
expect(done is not None, "exactly one chat/done ends the span turn")
expect("chat/turn_ack" in types, "turn_ack crossed the span")
tc = [f for f in frames if f.get("type") == "chat/tool_call"]
expect(any(f.get("tool") == "machine_status" for f in tc),
       "the driver's machine_status call crossed the span")
tr = [f for f in frames if f.get("type") == "chat/tool_result"]
expect(any(f.get("is_error") is False for f in tr),
       "the server's tool_result crossed back")
chunks = "".join(f.get("text", "") for f in frames
                 if f.get("type") == "chat/chunk")
expect("TEST DATA (scripted driver double" in chunks,
       "the reply chunks are the double's labeled test data")
expect("machine_status first line:" in chunks,
       "the reply quotes the real tool result")
if done:
    expect(done.get("state") == "ok", "done state ok")

proc.stdin.close()
try: proc.wait(timeout=5)
except Exception: proc.kill()
sys.exit(1 if fails else 0)
PYEOF
check "the full span turn: harness -> chatd -> bridge -> double -> server -> back" $?

grep -q "machine_status.*\[tailnet\]" "$S_HOME/tether.journal" 2>/dev/null
check "the server journal records the in-chat tool call (origin tailnet)" $?

echo "---"
if [ "$FAILURES" -eq 0 ]; then
    echo "SMOKE-SPAN: all checks passed"
    exit 0
fi
echo "SMOKE-SPAN: $FAILURES failure(s)"
exit 1
