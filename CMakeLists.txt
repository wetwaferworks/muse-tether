cmake_minimum_required(VERSION 3.16)
project(muse-tether C)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)

# The Tether server: pure C, libc + OS APIs only.
add_executable(tether-server
    server/main.c
    server/core.c
    server/tools.c
    server/filetools.c
    server/screen.c
    server/systools.c
    server/json.c
    server/dispatch.c
    server/listener.c
    server/transfer.c
    server/sha256.c
    server/input.c
    server/browser.c)
if(WIN32)
    # Winsock + adapter enumeration for the tailnet listener;
    # GDI + user for the capture_screen desktop capture.
    target_link_libraries(tether-server PRIVATE ws2_32 iphlpapi gdi32 user32)
endif()

# The chat rendezvous (Phase 3): pure C, spawned by the app over
# stdio; binds the tailnet chat listener and relays chat/1 frames.
add_executable(tether-chatd
    server/chatd_main.c
    server/chatd.c
    server/core.c
    server/json.c)
if(WIN32)
    target_link_libraries(tether-chatd PRIVATE ws2_32 iphlpapi)
else()
    target_link_libraries(tether-chatd PRIVATE pthread)
endif()

if(WIN32)
    # The Tether app: native Win32, Direct2D + DirectWrite through the
    # house draw layer (app/draw.h, app/draw_d2d.c).
    add_executable(muse-tether-app WIN32
        app/main.c
        app/tether.c
        app/update.c
        app/config.c
        app/agent.c
        app/remote.c
        app/session.c
        app/image.c
        app/panels.c
        app/perms.c
        app/voice.c
        app/voice_match.c
        app/settings.c
        app/palette_file.c
        app/keys.c
        app/account.c
        app/tray.c
        app/browser_panel.c
        app/draw_d2d.c
        server/json.c
        server/core.c)
    target_link_libraries(muse-tether-app PRIVATE d2d1 dwrite dwmapi ole32 windowscodecs comdlg32 shell32 advapi32 bcrypt)
endif()
