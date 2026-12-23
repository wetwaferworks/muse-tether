#!/bin/sh
# Muse Tether bench build check (bench tooling; not part of the product).
#
# What the workstation build (build.bat, MSVC) cannot be from here,
# this covers from the bench:
#   1. the server builds natively and passes the smoke test
#   2. the server cross-compiles for Windows with MinGW
#   3. the app cross-compiles for Windows with MinGW, warning-clean
#      under -std=c17 -Wall -Wextra (this is the app-side build check:
#      the window controls, the Connect wire, and the self-update all
#      compile or this fails)
#
# The MinGW driver is the win32-thread-model flavor from the bench
# toolroot when present, else x86_64-w64-mingw32-gcc from PATH.
#
# Usage: tests/build-check.sh
set -u
cd "$(dirname "$0")/.."
FAILURES=0

pass() { echo "PASS: $1"; }
fail() { echo "FAIL: $1"; FAILURES=$((FAILURES + 1)); }

MG="${MINGW_CC:-}"
if [ -z "$MG" ] && [ -x "$HOME/winetest/toolroot/usr/bin/x86_64-w64-mingw32-gcc-win32" ]; then
    MG="$HOME/winetest/toolroot/usr/bin/x86_64-w64-mingw32-gcc-win32"
fi
if [ -z "$MG" ]; then MG="x86_64-w64-mingw32-gcc"; fi

mkdir -p build

echo "== server, native =="
if gcc -std=c17 -Wall -Wextra -O2 -o build/tether-server \
        server/main.c server/core.c server/tools.c server/filetools.c server/screen.c server/systools.c server/transfer.c server/browser.c server/telemetry.c server/console.c server/tasks.c server/sha256.c server/input.c server/json.c server/dispatch.c server/listener.c server/pairing.c; then
    pass "server builds natively, warning-clean"
else
    fail "server native build"
fi

if ./tests/smoke.sh ./build/tether-server > build/smoke-latest.log 2>&1; then
    pass "smoke test ($(grep -c '^PASS' build/smoke-latest.log) checks)"
else
    fail "smoke test (see build/smoke-latest.log)"
fi

if ./tests/smoke-tools.sh ./build/tether-server > build/smoke-tools-latest.log 2>&1; then
    pass "tool suite smoke test ($(grep -c '^PASS' build/smoke-tools-latest.log) checks)"
else
    fail "tool suite smoke test (see build/smoke-tools-latest.log)"
fi

if ./tests/smoke-gate.sh ./build/tether-server > build/smoke-gate-latest.log 2>&1; then
    pass "Carl allow-all gate smoke test ($(grep -c '^PASS' build/smoke-gate-latest.log) checks)"
else
    fail "Carl allow-all gate smoke test (see build/smoke-gate-latest.log)"
fi

if ./tests/smoke-hands.sh ./build/tether-server > build/smoke-hands-latest.log 2>&1; then
    pass "server-hands smoke test ($(grep -c '^PASS' build/smoke-hands-latest.log) checks)"
else
    fail "server-hands smoke test (see build/smoke-hands-latest.log)"
fi

echo "== tool-list fragments parse (Phase 4 coordinator regression) =="
if gcc -std=c17 -Wall -Wextra -O2 -o build/test_tools_json \
        tests/test_tools_json.c server/tools.c server/filetools.c \
        server/screen.c server/systools.c server/transfer.c \
        server/sha256.c server/input.c server/browser.c server/telemetry.c server/console.c server/tasks.c server/listener.c server/pairing.c \
        server/dispatch.c server/core.c server/json.c -lpthread \
        && ./build/test_tools_json > build/test-tools-json-latest.log 2>&1; then
    pass "tool-list fragments parse ($(grep -c '^PASS' build/test-tools-json-latest.log) fragment checks)"
else
    fail "tool-list fragments parse (see build/test-tools-json-latest.log)"
fi

if ./tests/smoke-listener.sh ./build/tether-server > build/smoke-listener-latest.log 2>&1; then
    pass "listener smoke test ($(grep -c '^PASS' build/smoke-listener-latest.log) checks)"
else
    fail "listener smoke test (see build/smoke-listener-latest.log)"
fi

if ./tests/smoke-pairing.sh ./build/tether-server > build/smoke-pairing-latest.log 2>&1; then
    pass "short-code pairing smoke test ($(grep -c '^PASS' build/smoke-pairing-latest.log) checks)"
else
    fail "short-code pairing smoke test (see build/smoke-pairing-latest.log)"
fi

if ./tests/smoke-regressions.sh ./build/tether-server > build/smoke-regressions-latest.log 2>&1; then
    pass "code-review regression test ($(grep -c '^PASS' build/smoke-regressions-latest.log) checks)"
else
    fail "code-review regression test (see build/smoke-regressions-latest.log)"
fi

if ./tests/smoke-bridge.sh > build/smoke-bridge-latest.log 2>&1; then
    pass "bridge smoke test ($(grep -c '^PASS' build/smoke-bridge-latest.log) checks)"
else
    fail "bridge smoke test (see build/smoke-bridge-latest.log)"
fi

if ./tests/smoke-span.sh > build/smoke-span-latest.log 2>&1; then
    pass "full-span smoke test ($(grep -c '^PASS' build/smoke-span-latest.log) checks)"
else
    fail "full-span smoke test (see build/smoke-span-latest.log)"
fi

echo "== transfer tools (Phase 4 F-06.1), native unit test =="
if gcc -std=c17 -Wall -Wextra -O2 -o build/test_transfer \
        tests/test_transfer.c server/transfer.c server/sha256.c \
        server/core.c server/json.c \
        && ./build/test_transfer > build/test-transfer-latest.log 2>&1; then
    pass "transfer tools unit test ($(grep -c '^PASS' build/test-transfer-latest.log) checks)"
else
    fail "transfer tools unit test (see build/test-transfer-latest.log)"
fi

echo "== file senses (Operator's Toolkit, Scout), native unit test =="
if gcc -std=c17 -Wall -Wextra -O2 -o build/test_filetools \
        tests/test_filetools.c server/filetools.c server/sha256.c \
        server/core.c server/json.c \
        && ./build/test_filetools > build/test-filetools-latest.log 2>&1; then
    pass "file senses unit test ($(grep -c '^PASS' build/test-filetools-latest.log) checks)"
else
    fail "file senses unit test (see build/test-filetools-latest.log)"
fi

echo "== transfer client + wire smoke (Phase 4 F-06.2) =="
if gcc -std=c17 -Wall -Wextra -O2 -o build/transfer_harness \
        tests/transfer_harness.c server/listener.c server/pairing.c server/dispatch.c \
        server/transfer.c server/sha256.c server/input.c server/browser.c server/filetools.c server/telemetry.c server/console.c server/tasks.c server/core.c server/json.c -lpthread \
        && gcc -std=c17 -Wall -Wextra -O2 -o build/tether-put \
        client/tether-put.c server/json.c server/sha256.c \
        && gcc -std=c17 -Wall -Wextra -O2 -o build/fake_connect_proxy \
        tests/fake_connect_proxy.c -lpthread; then
    pass "transfer harness, client, and proxy build natively, warning-clean"
else
    fail "transfer harness/client/proxy build"
fi

if ./tests/smoke-transfer.sh > build/smoke-transfer-latest.log 2>&1; then
    pass "transfer wire smoke test ($(grep -c '^PASS' build/smoke-transfer-latest.log) checks)"
else
    fail "transfer wire smoke test (see build/smoke-transfer-latest.log)"
fi

echo "== input tools (Phase 4 F-01), harness + smoke =="
if gcc -std=c17 -Wall -Wextra -O2 -o build/input_harness \
        tests/input_harness.c server/dispatch.c server/input.c \
        server/transfer.c server/sha256.c server/browser.c server/filetools.c server/telemetry.c server/console.c server/tasks.c server/core.c server/json.c; then
    pass "input harness builds natively, warning-clean"
else
    fail "input harness build"
fi

if ./tests/smoke-input.sh ./build/input_harness > build/smoke-input-latest.log 2>&1; then
    pass "input smoke test ($(grep -c '^PASS' build/smoke-input-latest.log) checks)"
else
    fail "input smoke test (see build/smoke-input-latest.log)"
fi

echo "== server, Windows cross-compile =="
if "$MG" -std=c17 -Wall -Wextra -O2 -o build/tether-server.exe \
        server/main.c server/core.c server/tools.c server/filetools.c server/screen.c server/systools.c server/transfer.c server/browser.c server/telemetry.c server/console.c server/tasks.c server/sha256.c server/input.c server/json.c server/dispatch.c server/listener.c server/pairing.c -lws2_32 -liphlpapi -lgdi32 -luser32 -ladvapi32; then
    pass "server cross-compiles for Windows, warning-clean"
else
    fail "server Windows cross-compile"
fi

echo "== chatd rendezvous, native build, unit test, cross-compile =="
if gcc -std=c17 -Wall -Wextra -O2 -o build/tether-chatd \
        server/chatd_main.c server/chatd.c server/core.c server/json.c -lpthread \
        && gcc -std=c17 -Wall -Wextra -O2 -o build/test_chatd \
        tests/test_chatd.c server/chatd.c server/core.c server/json.c -lpthread \
        && ./build/test_chatd > build/test-chatd-latest.log 2>&1; then
    pass "chatd builds natively, warning-clean; unit test ($(grep -c '^PASS' build/test-chatd-latest.log) checks)"
else
    fail "chatd native build / unit test (see build/test-chatd-latest.log)"
fi

if "$MG" -std=c17 -Wall -Wextra -O2 -o build/tether-chatd.exe \
        server/chatd_main.c server/chatd.c server/core.c server/json.c \
        -lws2_32 -liphlpapi; then
    pass "chatd cross-compiles for Windows, warning-clean"
else
    fail "chatd Windows cross-compile"
fi

echo "== remote transport core, native unit test and loopback =="
if gcc -std=c17 -Wall -Wextra -O2 -o build/test_remote \
        tests/test_remote.c app/remote.c server/json.c \
        && gcc -std=c17 -Wall -Wextra -O2 -o build/bridge_double \
        tests/bridge_double.c server/json.c \
        && ./build/test_remote > build/test-remote-latest.log 2>&1 \
        && for s in notconfigured unreachable auth empty normal stop; do
               ./build/test_remote loopback $s >> build/test-remote-latest.log 2>&1 || exit 1
           done; then
    pass "remote transport core unit test ($(grep -c '^PASS' build/test-remote-latest.log) checks) and six loopback scenarios against the real chatd"
else
    fail "remote transport core test (see build/test-remote-latest.log)"
fi

echo "== session store, native unit test =="
if gcc -std=c17 -Wall -Wextra -O2 -o build/test_session \
        tests/test_session.c app/session.c app/config.c \
        server/core.c server/json.c \
        && ./build/test_session > build/test-session-latest.log 2>&1; then
    pass "session store unit test ($(grep -c '^PASS' build/test-session-latest.log) checks)"
else
    fail "session store unit test (see build/test-session-latest.log)"
fi

echo "== image attachment model, native unit test =="
if gcc -std=c17 -Wall -Wextra -O2 -o build/test_image \
        tests/test_image.c app/image.c \
        && ./build/test_image > build/test-image-latest.log 2>&1; then
    pass "image attachment model native test"
else
    fail "image attachment model native test (see build/test-image-latest.log)"
fi

echo "== panels logic, native unit test =="
# test_panels writes fixtures into /tmp/panels-test and assumes the
# directory exists (a pre-existing harness fragility: its write_file
# helper does not check fopen, so a missing directory segfaults the
# test rather than failing it; noted in the Phase 3 report).
mkdir -p /tmp/panels-test
if gcc -std=c17 -Wall -Wextra -O2 -Iapp -o build/test_panels \
        tests/test_panels.c app/panels.c server/json.c \
        && ./build/test_panels > build/test-panels-latest.log 2>&1; then
    pass "panels logic native test ($(tail -1 build/test-panels-latest.log))"
else
    fail "panels logic native test (see build/test-panels-latest.log)"
fi

echo "== permissions model, native unit test =="
if gcc -std=c17 -Wall -Wextra -O2 -o build/test_perms \
        tests/test_perms.c app/perms.c server/core.c \
        && ./build/test_perms > build/test-perms-latest.log 2>&1; then
    pass "permissions model native test ($(tail -1 build/test-perms-latest.log))"
else
    fail "permissions model native test (see build/test-perms-latest.log)"
fi

echo "== server setup model (in-app setup), native unit test =="
if gcc -std=c17 -Wall -Wextra -O2 -o build/test_srvconf \
        tests/test_srvconf.c app/srvconf.c server/core.c \
        && ./build/test_srvconf > build/test-srvconf-latest.log 2>&1; then
    pass "server setup model native test ($(tail -1 build/test-srvconf-latest.log))"
else
    fail "server setup model native test (see build/test-srvconf-latest.log)"
fi

echo "== settings and first-run, native unit test =="
if gcc -std=c17 -Wall -Wextra -O2 -o build/test_settings \
        tests/test_settings.c app/settings.c app/pairing.c app/srvconf.c app/config.c app/palette_file.c app/keys.c app/browser_panel.c app/remote.c app/tray.c server/core.c server/json.c \
        && ./build/test_settings > build/test-settings-latest.log 2>&1; then
    pass "settings native test ($(tail -1 build/test-settings-latest.log))"
else
    fail "settings native test (see build/test-settings-latest.log)"
fi

echo "== short-code pairing card model, native unit test =="
if gcc -std=c17 -Wall -Wextra -O2 -o build/test_pairing \
        tests/test_pairing.c app/pairing.c server/core.c server/json.c server/sha256.c \
        && ./build/test_pairing > build/test-pairing-latest.log 2>&1; then
    pass "short-code pairing native test ($(tail -1 build/test-pairing-latest.log))"
else
    fail "short-code pairing native test (see build/test-pairing-latest.log)"
fi

echo "== Phase 4 app surfaces, native unit test =="
if gcc -std=c17 -Wall -Wextra -O2 -o build/test_surfaces \
        tests/test_surfaces.c app/palette_file.c app/keys.c \
        app/account.c app/tray.c app/settings.c app/pairing.c app/srvconf.c app/config.c \
        app/browser_panel.c \
        server/core.c \
        && ./build/test_surfaces > build/test-surfaces-latest.log 2>&1; then
    pass "Phase 4 app surfaces native test ($(tail -1 build/test-surfaces-latest.log))"
else
    fail "Phase 4 app surfaces native test (see build/test-surfaces-latest.log)"
fi

echo "== browser tools + U-07 panel, native unit test =="
if gcc -std=c17 -Wall -Wextra -O2 -Iapp -o build/test_browser \
        tests/test_browser.c server/browser.c app/browser_panel.c \
        app/config.c server/core.c server/json.c \
        && ./build/test_browser > build/test-browser-latest.log 2>&1; then
    pass "browser tools native test ($(grep -c '^PASS' build/test-browser-latest.log) checks)"
else
    fail "browser tools native test (see build/test-browser-latest.log)"
fi

echo "== browser WebSocket layer (CDP transport), native unit test =="
if gcc -std=c17 -Wall -Wextra -O2 -o build/test_browser_ws \
        tests/test_browser_ws.c server/core.c server/json.c -lpthread \
        && ./build/test_browser_ws > build/test-browser-ws-latest.log 2>&1; then
    pass "browser websocket layer test ($(grep -c '^PASS' build/test-browser-ws-latest.log) checks)"
else
    fail "browser websocket layer test (see build/test-browser-ws-latest.log)"
fi

echo "== console tools (Operator's Toolkit), native unit test =="
if gcc -std=c17 -Wall -Wextra -O2 -o build/test_console \
        tests/test_console.c server/console.c server/core.c server/json.c \
        && ./build/test_console > build/test-console-latest.log 2>&1; then
    pass "console tools unit test ($(grep -c '^PASS' build/test-console-latest.log) checks)"
else
    fail "console tools unit test (see build/test-console-latest.log)"
fi

echo "== console tools, harness + live smoke =="
if gcc -std=c17 -Wall -Wextra -O2 -o build/console_harness \
        tests/console_harness.c server/dispatch.c server/console.c \
        server/transfer.c server/sha256.c server/input.c \
        server/browser.c server/filetools.c server/telemetry.c server/tasks.c server/core.c server/json.c; then
    pass "console harness builds natively, warning-clean"
else
    fail "console harness build"
fi

if ./tests/smoke-console.sh ./build/console_harness > build/smoke-console-latest.log 2>&1; then
    pass "console smoke test ($(grep -c '^PASS' build/smoke-console-latest.log) checks)"
else
    fail "console smoke test (see build/smoke-console-latest.log)"
fi

echo "== task system, native unit test =="
if gcc -std=c17 -Wall -Wextra -O2 -o build/test_tasks \
        tests/test_tasks.c server/tasks.c \
        server/core.c server/json.c -lpthread \
        && ./build/test_tasks > build/test-tasks-latest.log 2>&1; then
    pass "task system unit test ($(grep -c '^PASS' build/test-tasks-latest.log) checks)"
else
    fail "task system unit test (see build/test-tasks-latest.log)"
fi

echo "== telemetry tools (Operator's Toolkit), native unit test =="
if gcc -std=c17 -Wall -Wextra -O2 -o build/test_telemetry \
        tests/test_telemetry.c server/telemetry.c \
        server/core.c server/json.c \
        && ./build/test_telemetry > build/test-telemetry-latest.log 2>&1; then
    pass "telemetry tools native test ($(grep -c '^PASS' build/test-telemetry-latest.log) checks)"
else
    fail "telemetry tools native test (see build/test-telemetry-latest.log)"
fi

echo "== browser CDP live smoke (F-11/F-13 against a real Chromium) =="
if ./tests/smoke-cdp.sh ./build/tether-server > build/smoke-cdp-latest.log 2>&1; then
    if grep -q '^SKIP' build/smoke-cdp-latest.log; then
        pass "browser CDP live smoke skipped (no Chromium on this bench)"
    else
        pass "browser CDP live smoke test ($(grep -c '^PASS' build/smoke-cdp-latest.log) checks)"
    fi
else
    fail "browser CDP live smoke test (see build/smoke-cdp-latest.log)"
fi

echo "== voice matcher, native unit test =="
if gcc -std=c17 -Wall -Wextra -O2 -I app -o build/test_voice \
        tests/test_voice.c app/voice_match.c \
        && ./build/test_voice > build/test-voice-latest.log 2>&1; then
    pass "voice matcher unit test ($(sed -n 's/^test_voice: \([0-9][0-9]*\)\/.*/\1/p' build/test-voice-latest.log) checks)"
else
    fail "voice matcher unit test (see build/test-voice-latest.log)"
fi

echo "== voice probe (Eagle Ear model folder), Windows cross-compile + Wine =="
# app/voice.c is Windows-only, so its model-folder probe and DLL
# staging are exercised by a test that includes it, cross-compiled
# here and run under Wine where the bench has one (the toolroot
# loader directly: the wine-stable wrapper misreads the toolroot
# layout). No Wine: the run is skipped, the compile still counts.
if "$MG" -std=c17 -Wall -Wextra -O2 -I app -o build/test_voice_probe.exe \
        tests/test_voice_probe.c app/voice_match.c; then
    pass "voice probe test cross-compiles for Windows, warning-clean"
else
    fail "voice probe test Windows cross-compile"
fi
WINEBIN=""
if [ -x "$HOME/winetest/toolroot/usr/lib/wine/wine64" ]; then
    WINEBIN="$HOME/winetest/toolroot/usr/lib/wine/wine64"
elif command -v wine64 >/dev/null 2>&1; then
    WINEBIN="wine64"
elif command -v wine >/dev/null 2>&1; then
    WINEBIN="wine"
fi
if [ -n "$WINEBIN" ]; then
    if WINEDEBUG=-all "$WINEBIN" build/test_voice_probe.exe \
            > build/test-voice-probe-latest.log 2>&1; then
        pass "voice probe test under Wine ($(grep -c '^PASS' build/test-voice-probe-latest.log) checks)"
    else
        fail "voice probe test under Wine (see build/test-voice-probe-latest.log)"
    fi
else
    pass "voice probe test under Wine skipped (no Wine on this bench)"
fi

echo "== app, Windows cross-compile =="
# The application icon resource (app/app.rc) compiles in with
# windres, the toolroot flavor beside the MinGW driver when there
# is one, else the PATH name. -I app lets the .rc name app.ico
# bare, the same arrangement as the CMake build.
WR="$(dirname "$MG")/x86_64-w64-mingw32-windres"
if [ ! -x "$WR" ]; then WR="x86_64-w64-mingw32-windres"; fi
if "$WR" -I app -O coff -o build/app-res.o app/app.rc \
        && "$MG" -std=c17 -Wall -Wextra -O2 -mwindows -municode \
        -o build/muse-tether-app.exe \
        build/app-res.o \
        app/main.c app/tether.c app/update.c app/config.c app/agent.c \
        app/remote.c \
        app/session.c app/image.c app/panels.c app/perms.c \
        app/voice.c app/voice_match.c app/settings.c app/pairing.c app/srvconf.c app/draw_d2d.c \
        app/palette_file.c app/keys.c app/account.c app/tray.c app/browser_panel.c \
        server/json.c server/core.c \
        -ld2d1 -ldwrite -ldwmapi -lole32 -luser32 -lgdi32 -lwindowscodecs -lcomdlg32 -lshell32 -ladvapi32 -lbcrypt; then
    pass "app cross-compiles for Windows, warning-clean"
else
    fail "app Windows cross-compile"
fi

echo "== CMake build path (workstation-readiness Defect 1) =="
# The workstation builds with CMake and nothing else, so the
# CMake build itself is under test: configured and built fresh,
# natively (server, chatd, and the bench client together in the
# build root) and cross-compiled for Windows through the repo's
# toolchain file (the three Windows deliverables together).
mkdir -p build
rm -rf build/cmake-native build/cmake-mingw
if cmake -S . -B build/cmake-native -DCMAKE_BUILD_TYPE=Release \
        > build/cmake-native.log 2>&1 \
        && cmake --build build/cmake-native -j4 \
        >> build/cmake-native.log 2>&1 \
        && [ -x build/cmake-native/tether-server ] \
        && [ -x build/cmake-native/tether-chatd ] \
        && [ -x build/cmake-native/tether-put ]; then
    pass "CMake native build (server, chatd, tether-put in one directory)"
else
    fail "CMake native build (see build/cmake-native.log)"
fi
if cmake -S . -B build/cmake-mingw \
        -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-toolchain.cmake \
        -DCMAKE_C_COMPILER="$MG" -DCMAKE_BUILD_TYPE=Release \
        > build/cmake-mingw.log 2>&1 \
        && cmake --build build/cmake-mingw -j4 \
        >> build/cmake-mingw.log 2>&1 \
        && [ -f build/cmake-mingw/tether-server.exe ] \
        && [ -f build/cmake-mingw/tether-chatd.exe ] \
        && [ -f build/cmake-mingw/muse-tether-app.exe ]; then
    pass "CMake MinGW cross build (server, chatd, app in one directory)"
else
    fail "CMake MinGW cross build (see build/cmake-mingw.log)"
fi

echo "== RC compiler derivation (icon resource), configure probes =="
# The toolchain file (and the CMakeLists fallback) derive the
# windres name from the C compiler's name. Two configure-only
# probes pin the derivation's edges: the house flavor-suffixed
# driver derives its sibling windres, and a driver name with no
# "-gcc" in it (llvm-mingw's ...-clang) must NOT be adopted as
# its own resource compiler (the pre-fix derivation did exactly
# that, and the .rc build then failed with the C compiler fed
# a resource script). Fixture: symlinks to the real driver and
# windres under the names under test.
RCWR="$(dirname "$MG")/x86_64-w64-mingw32-windres"
if [ -x "$RCWR" ]; then
    RCFIX="build/rc-fixture"
    rm -rf "$RCFIX" build/rc-cfg-clang build/rc-cfg-gcc
    mkdir -p "$RCFIX"
    ln -sf "$MG" "$RCFIX/x86_64-w64-mingw32-gcc-win32"
    ln -sf "$RCWR" "$RCFIX/x86_64-w64-mingw32-windres"
    ln -sf "$MG" "$RCFIX/x86_64-w64-mingw32-clang"
    rc_ok=1
    if cmake -S . -B build/rc-cfg-gcc \
            -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-toolchain.cmake \
            -DCMAKE_C_COMPILER="$PWD/$RCFIX/x86_64-w64-mingw32-gcc-win32" \
            -DCMAKE_BUILD_TYPE=Release \
            > build/rc-cfg-gcc.log 2>&1 \
            && grep -q "^CMAKE_RC_COMPILER:FILEPATH=$PWD/$RCFIX/x86_64-w64-mingw32-windres\$" \
                       build/rc-cfg-gcc/CMakeCache.txt; then
        :
    else
        rc_ok=0
    fi
    if cmake -S . -B build/rc-cfg-clang \
            -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-toolchain.cmake \
            -DCMAKE_C_COMPILER="$PWD/$RCFIX/x86_64-w64-mingw32-clang" \
            -DCMAKE_BUILD_TYPE=Release \
            > build/rc-cfg-clang.log 2>&1 \
            && ! grep -q "^CMAKE_RC_COMPILER:FILEPATH=$PWD/$RCFIX/x86_64-w64-mingw32-clang\$" \
                         build/rc-cfg-clang/CMakeCache.txt; then
        :
    else
        rc_ok=0
    fi
    if [ "$rc_ok" -eq 1 ]; then
        pass "RC compiler derivation (gcc-named driver derives sibling windres; clang-named driver not self-adopted)"
    else
        fail "RC compiler derivation (see build/rc-cfg-gcc.log and build/rc-cfg-clang.log)"
    fi
else
    pass "RC compiler derivation probes skipped (no windres beside the MinGW driver)"
fi

echo "---"
if [ "$FAILURES" -eq 0 ]; then
    echo "BUILD CHECK: all passed"
    exit 0
fi
echo "BUILD CHECK: $FAILURES failure(s)"
exit 1
