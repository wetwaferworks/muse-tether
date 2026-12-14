#!/bin/sh
# Build the Muse Tether bridge natively on the bench (bench
# tooling exception: this is the one non-C file in bridge/, per
# docs/CHAT-SPAN.md section 5.1). Pure C17, libc + OS APIs only;
# links server/json.c read-only for parsing.
#
# Usage: bridge/build.sh [output-dir]   (default: build/)
set -eu
cd "$(dirname "$0")/.."
OUT="${1:-build}"
mkdir -p "$OUT"
CC="${CC:-gcc}"
$CC -std=c17 -Wall -Wextra -O2 -Ibridge -Iserver \
    -o "$OUT/tether-bridge" \
    bridge/main.c bridge/config.c bridge/journal.c bridge/proxy.c \
    bridge/chat_client.c bridge/mcp_client.c bridge/driver.c bridge/toolproto.c \
    server/json.c
$CC -std=c17 -Wall -Wextra -O2 -Ibridge -Iserver \
    -o "$OUT/tether-mcp-shim" \
    bridge/mcp_shim.c server/json.c
echo "built $OUT/tether-bridge and $OUT/tether-mcp-shim"
