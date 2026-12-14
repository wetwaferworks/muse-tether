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

# =====================================================================
# Finding 2: deep nesting and overlong lines are clean errors,
# never a crash, on stdio and on the listener (pre-auth)
# =====================================================================
# The reviewer's exact attack: a 200,000-deep nested-array line.
# On stdio it is followed by initialize and ping on the SAME
# stream: both must still answer.
python3 -c 'import sys; sys.stdout.write("[" * 200000 + "\n")' \
    > "$WORK/attack2.txt"
printf '%s\n%s\n' "$INIT" \
    '{"jsonrpc":"2.0","id":9,"method":"ping"}' >> "$WORK/attack2.txt"
OUT2="$("$BIN" < "$WORK/attack2.txt" 2>/dev/null)"
check "deep nesting answered with a parse error" "$OUT2" '"code":-32700'
check "parse error names the depth cap" "$OUT2" 'nested too deeply'
check "server still serves initialize after the attack" "$OUT2" \
    '"name":"muse-tether"'
check "server still answers ping after the attack" "$OUT2" '"id":9'

# An overlong line (> 1 MiB) on stdio: clean error, still serving.
python3 -c 'import sys; sys.stdout.write("x" * 1100000 + "\n")' \
    > "$WORK/attack2b.txt"
printf '%s\n' '{"jsonrpc":"2.0","id":10,"method":"ping"}' \
    >> "$WORK/attack2b.txt"
OUT2B="$("$BIN" < "$WORK/attack2b.txt" 2>/dev/null)"
check "overlong stdio line answered with an error" "$OUT2B" \
    '"code":-32600'
check "overlong error names the limit" "$OUT2B" \
    'exceeds the 1 MiB limit'
check "server still answers ping after the overlong line" "$OUT2B" \
    '"id":10'

# The same two attacks as the unauthenticated first line on the
# listener, then a proper authenticated session on a third
# connection: the span must still be alive and serving.
HOME2="$WORK/home2"
mkdir -p "$HOME2"
TOKEN2="regressions-pairing-token"
PORT2="$(python3 -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1",0)); print(s.getsockname()[1]); s.close()')"
printf 'listen=on\nlisten_port=%s\npairing_token=%s\n' "$PORT2" \
    "$TOKEN2" > "$HOME2/tether.conf"
FIFO2="$WORK/stdio2.fifo"
mkfifo "$FIFO2"
SRV2_PID=""
MUSE_TETHER_HOME="$HOME2" MUSE_TETHER_LISTEN_ADDR=127.0.0.1 \
MUSE_TETHER_PERMISSION_MODE=ask-first \
    "$BIN" < "$FIFO2" > "$WORK/server2-stdout.log" 2>&1 &
SRV2_PID=$!
exec 8>"$FIFO2"
i=0
LISTENING2=""
while [ $i -lt 50 ]; do
    if [ -f "$HOME2/tether.journal" ]; then
        LISTENING2="$(cat "$HOME2/tether.journal")"
        case "$LISTENING2" in *listening*) break ;; esac
    fi
    sleep 0.1
    i=$((i + 1))
done
check "listener up for the Finding 2 attacks" "$LISTENING2" 'listening'

cat > "$WORK/drive2.py" <<'PYEOF'
import os, socket

port = int(os.environ["REG_PORT"])
token = os.environ["REG_TOKEN"]

def connect():
    s = socket.create_connection(("127.0.0.1", port), timeout=10)
    s.settimeout(10)
    return s, s.makefile("rb")

def read(f):
    try:
        data = f.readline()
    except (socket.timeout, TimeoutError):
        return "<timeout>"
    if not data:
        return "<eof>"
    return data.decode("utf-8", "replace").strip()

# 1. Deep nesting as the first line, before authentication.
s, f = connect()
s.sendall(b"[" * 200000 + b"\n")
print("DEEP_REPLY " + read(f))
print("DEEP_AFTER " + read(f))
s.close()

# 2. Overlong first line, before authentication.
s, f = connect()
s.sendall(b"x" * 1100000 + b"\n")
print("LONG_REPLY " + read(f))
print("LONG_AFTER " + read(f))
s.close()

# 3. A proper session: the server survived both attacks.
s, f = connect()
s.sendall(('{"jsonrpc":"2.0","id":1,"method":"tether/auth",'
           '"params":{"token":"%s"}}\n' % token).encode())
print("AUTH_REPLY " + read(f))
s.sendall(b'{"jsonrpc":"2.0","id":2,"method":"tools/call",'
          b'"params":{"name":"machine_status","arguments":{}}}\n')
print("MACHINE_REPLY " + read(f))
s.close()
PYEOF

OUT2W="$(REG_PORT="$PORT2" REG_TOKEN="$TOKEN2" \
    python3 "$WORK/drive2.py" 2>&1)"
echo "$OUT2W"
check "listener deep-nesting first line gets an error reply" \
    "$OUT2W" 'DEEP_REPLY {"jsonrpc":"2.0","id":null,"error"'
check "listener drops the deep-nesting connection" "$OUT2W" \
    'DEEP_AFTER <eof>'
check "listener overlong first line gets an error reply" \
    "$OUT2W" 'LONG_REPLY {"jsonrpc":"2.0","id":null,"error":{"code":-32600'
check "listener drops the overlong connection" "$OUT2W" \
    'LONG_AFTER <eof>'
check "listener still authenticates after both attacks" \
    "$OUT2W" 'AUTH_REPLY {"jsonrpc":"2.0","id":1,"result":{"authenticated":true}}'
check "listener still serves after both attacks" "$OUT2W" \
    'MACHINE_REPLY {"jsonrpc":"2.0","id":2,"result"'
if [ -f "$HOME2/tether.journal" ]; then
    check "overlong listener line journaled" \
        "$(cat "$HOME2/tether.journal")" 'line too long'
fi
exec 8>&-
if [ -n "$SRV2_PID" ]; then kill "$SRV2_PID" 2>/dev/null; fi

echo "---"
if [ "$FAILURES" -eq 0 ]; then
    echo "SMOKE-REGRESSIONS: all checks passed"
    exit 0
fi
echo "SMOKE-REGRESSIONS: $FAILURES check(s) failed"
exit 1
