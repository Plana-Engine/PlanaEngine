# Keeps Ninja's MSVC header dependency tracking correct on localized (non-English) Visual Studio installs.
#
# Ninja records header dependencies (`deps = msvc`) by byte-matching each `cl /showIncludes` line against
# `msvc_deps_prefix`. A localized cl prints a non-ASCII prefix (Korean: "참고: 포함 파일: ") encoded in the
# console code page of the *build*, while CMake writes the prefix in the console code page of the *configure*.
# If the two differ (e.g. scripts/dev/launcher.ps1 switches the console to UTF-8 while a stock Korean console is
# CP949), no line matches and Ninja silently stores zero dependencies for every object compiled in that run,
# so later header edits do not rebuild those objects. Setting VSLANG=1033 does not help unless the English
# Visual Studio language pack is installed.
#
# When the detected prefix is not plain ASCII, this module builds a tiny compiler launcher
# (cmake/showincludes/ShowIncludesLauncher.cpp) that rewrites the localized prefix, in whatever code page cl
# used, to the ASCII "Note: including file: ", and tells Ninja to match that ASCII prefix instead. English
# toolchains (CI) are untouched. PLANA_SHOWINCLUDES_LAUNCHER is that launcher, or empty when none is needed.
#
# Include after project().

set(PLANA_SHOWINCLUDES_LAUNCHER "")

if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "MSVC" OR NOT CMAKE_GENERATOR MATCHES "Ninja")
    return()
endif()

set(_plana_showincludes_prefix "${CMAKE_CXX_CL_SHOWINCLUDES_PREFIX}")
if(_plana_showincludes_prefix STREQUAL "" OR NOT _plana_showincludes_prefix MATCHES "[^ -~]")
    unset(_plana_showincludes_prefix)
    return()
endif()

set(_plana_showincludes_dir "${CMAKE_BINARY_DIR}/showincludes")
set(_plana_showincludes_source "${CMAKE_CURRENT_LIST_DIR}/showincludes/ShowIncludesLauncher.cpp")
set(_plana_showincludes_exe "${_plana_showincludes_dir}/ShowIncludesLauncher.exe")

if(NOT EXISTS "${_plana_showincludes_exe}" OR "${_plana_showincludes_source}" IS_NEWER_THAN "${_plana_showincludes_exe}")
    # Static CRT so the launcher has no DLL dependencies. Scoped with block(): leaking even an empty
    # CMAKE_MSVC_RUNTIME_LIBRARY into the project would drop /MDd from every target (CRT mismatch with vcpkg DLLs).
    block(SCOPE_FOR VARIABLES PROPAGATE _plana_showincludes_built _plana_showincludes_log)
        set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")
        try_compile(_plana_showincludes_built
            SOURCES "${_plana_showincludes_source}"
            COMPILE_DEFINITIONS /utf-8 /W4 /EHsc
            CXX_STANDARD 23
            CXX_STANDARD_REQUIRED ON
            COPY_FILE "${_plana_showincludes_exe}"
            OUTPUT_VARIABLE _plana_showincludes_log
        )
    endblock()
    if(NOT _plana_showincludes_built)
        message(WARNING
            "Could not build ShowIncludesLauncher; header dependency tracking may break when the console code "
            "page changes between configure and build. Delete build/<preset>/.ninja_deps after such builds.\n"
            "${_plana_showincludes_log}")
        unset(_plana_showincludes_log)
        unset(_plana_showincludes_built)
        unset(_plana_showincludes_prefix)
        return()
    endif()
    unset(_plana_showincludes_log)
    unset(_plana_showincludes_built)
endif()

file(CONFIGURE OUTPUT "${_plana_showincludes_dir}/ShowIncludesPrefix.txt" CONTENT "${_plana_showincludes_prefix}")

set(PLANA_SHOWINCLUDES_LAUNCHER "${_plana_showincludes_exe}")
list(PREPEND CMAKE_CXX_COMPILER_LAUNCHER "${_plana_showincludes_exe}")
set(CMAKE_CXX_CL_SHOWINCLUDES_PREFIX "Note: including file: ")
set(CMAKE_CL_SHOWINCLUDES_PREFIX "Note: including file: ")
message(STATUS "MSVC /showIncludes prefix is localized; normalizing it with ${_plana_showincludes_exe}")

unset(_plana_showincludes_dir)
unset(_plana_showincludes_source)
unset(_plana_showincludes_exe)
unset(_plana_showincludes_prefix)
