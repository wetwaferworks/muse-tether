cmake_minimum_required(VERSION 3.16)
project(muse-tether C)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

# Every executable lands in one directory (the build directory's
# root, for single- and multi-config generators alike): the app
# starts tether-server.exe from beside its own executable and
# spawns tether-chatd.exe the same way, so the three must sit
# together wherever the build puts them. build.bat additionally
# copies them beside itself, which is the checkout layout the
# self-update expects.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
foreach(cfg DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_${cfg} "${CMAKE_BINARY_DIR}")
endforeach()

# The house warning level, on every compiler: the bench build
# check compiles the same sources warning-clean under these.
if(MSVC)
    add_compile_options(/W4)
else()
    add_compile_options(-Wall -Wextra)
endif()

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
    server/pairing.c
    server/transfer.c
    server/sha256.c
    server/input.c
    server/browser.c
    server/telemetry.c
    server/console.c
    server/tasks.c)
if(WIN32)
    # Winsock + adapter enumeration for the tailnet listener;
    # GDI + user for the capture_screen desktop capture;
    # advapi32 for the telemetry list_services enumeration.
    target_link_libraries(tether-server PRIVATE ws2_32 iphlpapi gdi32 user32 advapi32)
elseif(UNIX)
    target_link_libraries(tether-server PRIVATE pthread)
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

# The bench transfer client (Phase 4, F-06.2): bench-side
# tooling, NOT part of the Windows product build. Pure C, POSIX
# sockets only (its header says so), so it is a target on POSIX
# hosts, where the bench runs it; the Windows deliverables are
# the three executables above and below.
if(NOT WIN32)
    add_executable(tether-put
        client/tether-put.c
        server/json.c
        server/sha256.c)
endif()

if(WIN32)
    # The Tether app: native Win32, Direct2D + DirectWrite through the
    # house draw layer (app/draw.h, app/draw_d2d.c).
    # The resource compiler must match the C compiler's flavor.
    # The MinGW toolchain file (cmake/mingw-w64-toolchain.cmake)
    # names the windres beside the C compiler; this is the second
    # net for a cache the platform already filled with its bare
    # "windres" fallback (which the -win32 / -posix driver
    # suffixes cause, and which is not on PATH in the bench
    # toolroot arrangement): if the cached value is exactly that
    # fallback and a sibling windres exists, use the sibling. An
    # explicit -DCMAKE_RC_COMPILER with any other value, and MSVC
    # (rc.exe), are untouched.
    if(MINGW AND DEFINED CACHE{CMAKE_RC_COMPILER}
            AND "$CACHE{CMAKE_RC_COMPILER}" STREQUAL "windres")
        get_filename_component(_mt_cc_dir "${CMAKE_C_COMPILER}" DIRECTORY)
        get_filename_component(_mt_cc_name "${CMAKE_C_COMPILER}" NAME)
        string(REGEX REPLACE "-gcc.*$" "-windres" _mt_windres "${_mt_cc_name}")
        # Only a changed name is a derivation (see the toolchain
        # file): an unchanged one is the compiler itself, never a
        # resource compiler.
        if(NOT _mt_windres STREQUAL _mt_cc_name
                AND EXISTS "${_mt_cc_dir}/${_mt_windres}")
            set(CMAKE_RC_COMPILER "${_mt_cc_dir}/${_mt_windres}"
                CACHE FILEPATH "Resource compiler (beside the C compiler)"
                FORCE)
        endif()
    endif()
    enable_language(RC)
    add_executable(muse-tether-app WIN32
        app/app.rc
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
        app/pairing.c
        app/voice.c
        app/voice_match.c
        app/settings.c
        app/srvconf.c
        app/palette_file.c
        app/keys.c
        app/account.c
        app/tray.c
        app/browser_panel.c
        app/draw_d2d.c
        server/json.c
        server/core.c)
    # app/ on the include path so app.rc finds app.ico by its bare
    # name under both resource compilers (rc.exe and windres); the
    # C sources are unaffected (they include by basename already).
    target_include_directories(muse-tether-app PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/app)
    # user32/gdi32 are in MSVC's default library set but not in
    # MinGW's: name them, so the MinGW build links like the MSVC
    # one. -municode is MinGW-only (the app entry is wWinMain);
    # MSVC selects the wide entry from the subsystem defaults.
    target_link_libraries(muse-tether-app PRIVATE d2d1 dwrite dwmapi ole32 windowscodecs comdlg32 shell32 advapi32 bcrypt user32 gdi32)
    if(MINGW)
        target_link_options(muse-tether-app PRIVATE -municode)
    endif()
endif()
