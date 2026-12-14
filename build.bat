@echo off
rem Muse Tether - Windows build.
rem
rem This script is a thin driver over CMake (see BUILDING.md):
rem CMake plus a C compiler is the whole requirement. No Visual
rem Studio or Build Tools install is needed: with MinGW-w64 on
rem PATH the MinGW Makefiles generator is used; in a Developer
rem Command Prompt (cl.exe on PATH) CMake's default (Visual
rem Studio) generator is used. On success the executables are
rem copied beside this script, which is the layout the app and
rem its self-update expect (the app starts tether-server.exe
rem from beside its own executable).
setlocal
cd /d "%~dp0"

where cmake >nul 2>nul
if errorlevel 1 (
    echo cmake.exe was not found on PATH.
    echo Install CMake from https://cmake.org/download/ and run this again.
    endlocal
    exit /b 1
)

where cl >nul 2>nul
if not errorlevel 1 goto :vs
where mingw32-make >nul 2>nul
if not errorlevel 1 goto :mingw
echo No usable C compiler setup was found: neither a Developer
echo Command Prompt (cl.exe) nor MinGW-w64 (mingw32-make) is on PATH.
echo Install MinGW-w64, for example:
echo     winget install -e --id BrechtSanders.WinLibs.POSIX.UCRT
echo or open a Developer Command Prompt, then run this again.
endlocal
exit /b 1

:vs
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
if errorlevel 1 goto :fail
goto :build

:mingw
cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
if errorlevel 1 goto :fail

:build
cmake --build build --config Release
if errorlevel 1 goto :fail

rem Collect the deliverables beside this script. CMake puts them
rem in the build directory's root; the per-config subfolder check
rem covers a build tree configured before that was true.
for %%F in (tether-server.exe tether-chatd.exe muse-tether-app.exe) do (
    if exist "build\%%F" copy /y "build\%%F" "%%F" >nul
    if exist "build\Release\%%F" copy /y "build\Release\%%F" "%%F" >nul
    if not exist "%%F" (
        echo Expected output %%F was not produced by the build.
        goto :fail
    )
)

echo.
echo Built: tether-server.exe, tether-chatd.exe, muse-tether-app.exe
endlocal
exit /b 0

:fail
echo.
echo BUILD FAILED - see the output above.
echo If CMake reported a generator mismatch, delete the build
echo folder and run this again: CMake caches its generator choice.
endlocal
exit /b 1
