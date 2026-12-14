# Cross-compile Muse Tether for 64-bit Windows with MinGW-w64,
# from a Linux or macOS host:
#
#   cmake -S . -B build-win \
#       -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-toolchain.cmake \
#       -DCMAKE_BUILD_TYPE=Release
#   cmake --build build-win
#
# The compiler driver is the plain PATH name; the bench build
# check overrides it with -DCMAKE_C_COMPILER=<driver> to use its
# flavor-resolved toolroot driver. A command-line or cache value
# always wins over this file: only set the default when the cache
# does not already carry a compiler (the toolchain file runs
# before the cache is consulted for project(), but a plain
# assignment here would shadow the cache entry).
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
if(NOT DEFINED CACHE{CMAKE_C_COMPILER})
    set(CMAKE_C_COMPILER x86_64-w64-mingw32-gcc)
endif()
set(CMAKE_FIND_ROOT_PATH /usr/x86_64-w64-mingw32)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
