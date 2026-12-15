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
# The resource compiler (the app's icon, app/app.rc) must be the
# windres of the same flavor, found beside the C compiler: the
# platform's own search derives its name from the compiler's
# prefix, which the flavor-suffixed driver names
# (x86_64-w64-mingw32-gcc-win32 and friends) defeat, and its bare
# "windres" fallback is not on PATH in the bench toolroot
# arrangement. Same courtesy as the C compiler above: a cache or
# command-line value always wins.
if(NOT DEFINED CACHE{CMAKE_RC_COMPILER} AND DEFINED CACHE{CMAKE_C_COMPILER})
    get_filename_component(_mt_cc_dir "$CACHE{CMAKE_C_COMPILER}" DIRECTORY)
    get_filename_component(_mt_cc_name "$CACHE{CMAKE_C_COMPILER}" NAME)
    string(REGEX REPLACE "-gcc.*$" "-windres" _mt_windres "${_mt_cc_name}")
    # The derivation must actually derive: for a driver name
    # with no "-gcc" in it (llvm-mingw's ...-clang), the replace
    # is a no-op, the "derived" path is the compiler itself, and
    # EXISTS happily confirms it - which would adopt the C
    # compiler as its own resource compiler and fail the .rc
    # build with the compiler fed a resource script. Only a
    # changed name is a derivation.
    if(NOT _mt_windres STREQUAL _mt_cc_name
            AND EXISTS "${_mt_cc_dir}/${_mt_windres}")
        set(CMAKE_RC_COMPILER "${_mt_cc_dir}/${_mt_windres}"
            CACHE FILEPATH "Resource compiler (beside the C compiler)")
    endif()
endif()
set(CMAKE_FIND_ROOT_PATH /usr/x86_64-w64-mingw32)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
