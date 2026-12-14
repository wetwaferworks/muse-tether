@echo off
rem Muse Tether - Windows build with MSVC.
rem Run from a "Developer Command Prompt for VS" (or any prompt where
rem cl.exe is on PATH), from the repository root.
setlocal

echo Building tether-server.exe ...
cl /nologo /std:c17 /W4 /O2 /Fe:tether-server.exe ^
    server\main.c server\core.c server\tools.c server\filetools.c server\screen.c server\systools.c server\transfer.c server\browser.c server\sha256.c server\input.c server\json.c server\dispatch.c server\listener.c ws2_32.lib iphlpapi.lib gdi32.lib user32.lib
if errorlevel 1 goto :fail

echo Building tether-chatd.exe ...
cl /nologo /std:c17 /W4 /O2 /Fe:tether-chatd.exe ^
    server\chatd_main.c server\chatd.c server\core.c server\json.c ws2_32.lib iphlpapi.lib
if errorlevel 1 goto :fail

echo Building muse-tether-app.exe ...
cl /nologo /std:c17 /W4 /O2 /Fe:muse-tether-app.exe ^
    app\main.c app\tether.c app\update.c app\config.c app\agent.c app\remote.c app\session.c app\image.c app\panels.c app\perms.c app\voice.c app\voice_match.c app\settings.c app\draw_d2d.c app\palette_file.c app\keys.c app\account.c app\tray.c app\browser_panel.c ^
    server\json.c server\core.c ^
    /link /SUBSYSTEM:WINDOWS d2d1.lib dwrite.lib dwmapi.lib ole32.lib user32.lib gdi32.lib windowscodecs.lib comdlg32.lib shell32.lib advapi32.lib bcrypt.lib
if errorlevel 1 goto :fail

echo.
echo Built: tether-server.exe, tether-chatd.exe, muse-tether-app.exe
endlocal
exit /b 0

:fail
echo.
echo BUILD FAILED - see the compiler output above.
endlocal
exit /b 1
