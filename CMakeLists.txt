cmake_minimum_required(VERSION 3.25)

# ------------------------------------------------------------------------------
# Pre-project options & vcpkg toolchain/feature wiring
# (Must precede project() so vcpkg manifest mode picks up features cleanly)
# ------------------------------------------------------------------------------
option(PLANA_HEADLESS_ONLY "Build without windowing/GUI dependencies (SDL3)" OFF)
option(PLANA_BUILD_COOKER "Build offline glTF 2.0 and texture asset cooker" ON)
option(PLANA_ENABLE_TRACY "Enable Tracy CPU/GPU profiler instrumentation" OFF)
option(PLANA_BUILD_TESTS "Build PlanaEngine automated test suite" ON)
option(PLANA_SHIPPING "Build shipping game executables without agent, Editor, CLI and tests" OFF)
# The Editor is a tool on top of the engine: turning it off still builds the windowed engine, games and every engine
# test, so an Editor compile error never blocks them. Shipping builds force it off. It links
# no window library, so headless builds have it too, and its tests run wherever the engine tests do.
option(PLANA_BUILD_EDITOR "Build the Editor (tools/editor) into the CLI and the tests" ON)
if(PLANA_SHIPPING)
    set(PLANA_BUILD_EDITOR OFF)
endif()
if(PLANA_SHIPPING AND PLANA_BUILD_TESTS)
    message(FATAL_ERROR "PLANA_SHIPPING builds no tests (they link the development tools); set PLANA_BUILD_TESTS=OFF")
endif()
# Development builds (the debug presets): each game module is a DLL the running engine can swap (runtime::GameLibrary).
# The engine stays one executable, which exports what game code uses (cmake/PlanaGameProject.cmake); plana_tests links
# every game statically either way.
option(PLANA_GAME_MODULE_DLL "Build each game module as a DLL its executable loads" OFF)
if(PLANA_SHIPPING AND PLANA_GAME_MODULE_DLL)
    message(FATAL_ERROR "PLANA_SHIPPING links the game into one executable; set PLANA_GAME_MODULE_DLL=OFF")
endif()
# The installer and launcher people get with a release (tools/launcher). Its window needs Windows; the rest of it is a
# library every build tests. The windows-launcher preset builds the one file that is handed out.
set(_plana_build_launcher_default OFF)
if(CMAKE_HOST_WIN32 AND NOT PLANA_HEADLESS_ONLY AND NOT PLANA_SHIPPING)
    set(_plana_build_launcher_default ON)
endif()
option(PLANA_BUILD_LAUNCHER "Build the installer and launcher program" ${_plana_build_launcher_default})
option(PLANA_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" ON)
option(PLANA_ENFORCE_STYLE "Enforce clang-tidy and clang-format coding style checks" ON)
# ON only in CI's clang-tidy jobs (.github/workflows/ci.yml, scripts/ci/object_shard.py); elsewhere
# scripts/check/pre_pr_check.ps1 and scripts/check/check.sh run clang-tidy on the changed files.
option(PLANA_CLANG_TIDY_ON_COMPILE "Run clang-tidy on each C++ file as it compiles (needs PLANA_ENFORCE_STYLE)" OFF)
# PC builds only (scripts/dev/build.ps1): gameplay and game libraries precompile World.h, which nearly halves the rebuild
# after a game .cpp edit. CI builds without it, so a missing #include still fails there; a compiler cache (sccache)
# cannot cache precompiled-header compiles.
option(PLANA_PRECOMPILED_HEADERS "Precompile World.h in gameplay and game libraries" OFF)
option(PLANA_COMPILER_CACHE "Share compiled objects between the worktrees of this PC (cmake/CompilerCache.cmake)" OFF)
# Sanitizer build (GCC/Clang only): empty = none, address = AddressSanitizer + UndefinedBehaviorSanitizer,
# thread = ThreadSanitizer. The two cannot share one build, so each has its own headless-sanitize-* preset.
set(PLANA_SANITIZER "" CACHE STRING "Sanitizer build: empty (none), address or thread")
set_property(CACHE PLANA_SANITIZER PROPERTY STRINGS "" address thread)
# Line coverage (GCC/Clang, gcov format). Linux CI turns it on for headless-debug and fails a pull request whose
# changed lines the tests do not run (scripts/ci/coverage.sh).
option(PLANA_ENABLE_COVERAGE "Instrument every target for gcov line coverage" OFF)

# Windows shipping builds link every library and the Visual C++ runtime statically, so the game package holds one
# executable and no DLLs beside it (plana_cooker --package). Set before project(), which loads the vcpkg toolchain.
if(PLANA_SHIPPING AND CMAKE_HOST_WIN32)
    set(VCPKG_TARGET_TRIPLET "x64-windows-static")
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")
endif()
# Shipping builds install only the libraries a game or the cooker links; the game's own go into the package's
# ThirdPartyNotices.txt.
if(NOT PLANA_HEADLESS_ONLY)
    list(APPEND VCPKG_MANIFEST_FEATURES "window")
endif()
if(NOT PLANA_SHIPPING)
    list(APPEND VCPKG_MANIFEST_FEATURES "development")
endif()
if(PLANA_BUILD_TESTS)
    list(APPEND VCPKG_MANIFEST_FEATURES "tests")
endif()
if(PLANA_BUILD_COOKER)
    list(APPEND VCPKG_MANIFEST_FEATURES "cooker")
endif()
if(PLANA_BUILD_LAUNCHER)
    list(APPEND VCPKG_MANIFEST_FEATURES "launcher")
endif()
if(PLANA_ENABLE_TRACY)
    list(APPEND VCPKG_MANIFEST_FEATURES "tracy")
endif()
if(VCPKG_MANIFEST_FEATURES)
    list(REMOVE_DUPLICATES VCPKG_MANIFEST_FEATURES)
endif()

# vcpkg reads the compiler of the ports from CC and CXX. Clang and GCC pass Jolt's DVec3 differently, so engine code
# that calls a Jolt built by the other one crashes.
if(NOT CMAKE_HOST_WIN32)
    if(CMAKE_C_COMPILER)
        set(ENV{CC} "${CMAKE_C_COMPILER}")
    endif()
    if(CMAKE_CXX_COMPILER)
        set(ENV{CXX} "${CMAKE_CXX_COMPILER}")
    endif()
endif()

set(VCPKG_OVERLAY_PORTS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/vcpkg-overlays/ports"
    CACHE STRING "PlanaEngine local vcpkg overlay ports")

if(NOT DEFINED CMAKE_TOOLCHAIN_FILE OR "${CMAKE_TOOLCHAIN_FILE}" STREQUAL "")
    if(DEFINED ENV{VCPKG_ROOT} AND EXISTS "$ENV{VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake")
        set(CMAKE_TOOLCHAIN_FILE "$ENV{VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake"
            CACHE FILEPATH "vcpkg CMake toolchain file")
    elseif(DEFINED ENV{VCINSTALLDIR} AND EXISTS "$ENV{VCINSTALLDIR}/vcpkg/scripts/buildsystems/vcpkg.cmake")
        file(TO_CMAKE_PATH "$ENV{VCINSTALLDIR}/vcpkg/scripts/buildsystems/vcpkg.cmake" _plana_vs_vcpkg)
        set(CMAKE_TOOLCHAIN_FILE "${_plana_vs_vcpkg}"
            CACHE FILEPATH "Visual Studio bundled vcpkg CMake toolchain file")
        unset(_plana_vs_vcpkg)
    endif()
endif()

project(PlanaEngine
    VERSION 0.1.0
    DESCRIPTION "AI-First AAA Open-World Game Engine"
    LANGUAGES CXX
)

if(WIN32)
    enable_language(RC)
endif()

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Every MSVC configuration, Release included, writes a PDB next to each executable, so crash callstacks name functions
# and lines and minidumps open with symbols (platform/CrashHandler.h). A compiler cache (CI sets
# CMAKE_CXX_COMPILER_LAUNCHER=sccache) cannot cache objects whose debug info goes to a shared PDB (/Zi), so it embeds
# the debug info in each object (/Z7) instead; the linker still writes the PDB.
if(MSVC)
    if(PLANA_COMPILER_CACHE OR CMAKE_CXX_COMPILER_LAUNCHER MATCHES "sccache|ccache")
        set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT "Embedded")
    else()
        set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT "ProgramDatabase")
    endif()
    add_link_options(
        $<$<CONFIG:Release,MinSizeRel>:/DEBUG>
        $<$<CONFIG:Release,MinSizeRel>:/OPT:REF>
        $<$<CONFIG:Release,MinSizeRel>:/OPT:ICF>
    )
endif()

# Localized MSVC (e.g. Korean VS): keep Ninja header deps independent of the console code page.
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/ShowIncludesLauncher.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/CompilerCache.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/VisualStudioSolution.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/BuildRecord.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/LinkWhileRunning.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/RebuildCommand.cmake")

# ------------------------------------------------------------------------------
# Automated Coding Style & Naming Enforcement (clang-tidy + clang-format)
# ------------------------------------------------------------------------------
set(_plana_llvm_hints "")
if(DEFINED ENV{VCINSTALLDIR})
    file(TO_CMAKE_PATH "$ENV{VCINSTALLDIR}/Tools/Llvm/x64/bin" _plana_vs_llvm)
    list(APPEND _plana_llvm_hints "${_plana_vs_llvm}")
    unset(_plana_vs_llvm)
endif()

set(PLANA_CLANG_FORMAT_REQUIRED_MAJOR 22)
find_program(PLANA_CLANG_FORMAT_EXE NAMES clang-format HINTS ${_plana_llvm_hints})
if(PLANA_CLANG_FORMAT_EXE)
    execute_process(
        COMMAND "${PLANA_CLANG_FORMAT_EXE}" --version
        OUTPUT_VARIABLE _plana_clang_format_version
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    if(NOT _plana_clang_format_version MATCHES "version ${PLANA_CLANG_FORMAT_REQUIRED_MAJOR}[.]")
        message(WARNING
            "${PLANA_CLANG_FORMAT_EXE} is not clang-format ${PLANA_CLANG_FORMAT_REQUIRED_MAJOR} "
            "(${_plana_clang_format_version}); plana_coding_style_check will skip the clang-format part. "
            "Install clang-format 22.1.3 and pass -DPLANA_CLANG_FORMAT_EXE=<path>.")
    endif()
    unset(_plana_clang_format_version)
endif()
find_program(PLANA_CLANG_TIDY_EXE NAMES clang-tidy HINTS ${_plana_llvm_hints})
unset(_plana_llvm_hints)

if(PLANA_ENFORCE_STYLE AND PLANA_CLANG_TIDY_ON_COMPILE AND PLANA_CLANG_TIDY_EXE)
    set(_plana_tidy_args "--quiet")
    # Query-based custom checks (cmake/ClangTidyCustomChecks.yaml) need a clang-tidy built with
    # --experimental-custom-checks (some distro builds of clang-tidy 21 lack it), so probe the option instead of
    # the version, and stop configuring without it: a build that silently skipped them let the custom-* rules
    # slip through to CI. Merge them into a build-local copy of .clang-tidy so clang-tidy runs outside this build
    # (editors, other tools) never parse the CustomChecks key.
    execute_process(
        COMMAND "${PLANA_CLANG_TIDY_EXE}" --version
        OUTPUT_VARIABLE _plana_clang_tidy_version
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    execute_process(
        COMMAND "${PLANA_CLANG_TIDY_EXE}" --help
        OUTPUT_VARIABLE _plana_clang_tidy_help
        ERROR_QUIET
    )
    if(_plana_clang_tidy_help MATCHES "--experimental-custom-checks")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
            "${CMAKE_SOURCE_DIR}/.clang-tidy" "${CMAKE_SOURCE_DIR}/cmake/ClangTidyCustomChecks.yaml")
        file(READ "${CMAKE_SOURCE_DIR}/.clang-tidy" _plana_tidy_base)
        file(READ "${CMAKE_SOURCE_DIR}/cmake/ClangTidyCustomChecks.yaml" _plana_tidy_custom)
        set(_plana_tidy_config "${CMAKE_BINARY_DIR}/clang-tidy-with-custom-checks.yaml")
        file(CONFIGURE OUTPUT "${_plana_tidy_config}" CONTENT "${_plana_tidy_base}\n${_plana_tidy_custom}" @ONLY)
        list(APPEND _plana_tidy_args
            "--experimental-custom-checks" "--config-file=${_plana_tidy_config}" "--checks=custom-*")
        unset(_plana_tidy_base)
        unset(_plana_tidy_custom)
        unset(_plana_tidy_config)
    else()
        message(FATAL_ERROR
            "${PLANA_CLANG_TIDY_EXE} (${_plana_clang_tidy_version}) has no --experimental-custom-checks, so it cannot "
            "run the custom-* checks in cmake/ClangTidyCustomChecks.yaml. Install clang-tidy 22 (Visual Studio \"C++ Clang tools\" component or "
            "pip install clang-tidy==22.1.8) and reconfigure, pointing -DPLANA_CLANG_TIDY_EXE=<path> at it if "
            "another clang-tidy comes first on PATH.")
    endif()
    unset(_plana_clang_tidy_version)
    unset(_plana_clang_tidy_help)
    if(MSVC)
        # clang-cl does not understand the -std:c++23 that CMake passes to cl.exe and would parse as C++14, so name
        # the language standard for clang-tidy directly.
        list(APPEND _plana_tidy_args "--extra-arg=/clang:-std=c++23"
            "--extra-arg=/clang:-Wno-unused-command-line-argument")
    else()
        # clang-tidy parses the real compile command, so GCC-only flags (e.g. -Wno-maybe-uninitialized) would be
        # reported as clang-diagnostic-unknown-warning-option errors.
        # GCC-only options that clang rejects outright are dropped instead (-fno-gnu-unique: game module .so).
        list(APPEND _plana_tidy_args "--extra-arg=-Wno-unknown-warning-option" "--removed-arg=-fno-gnu-unique")
    endif()
    set(CMAKE_CXX_CLANG_TIDY "${PLANA_CLANG_TIDY_EXE};${_plana_tidy_args}")
    unset(_plana_tidy_args)
    # Files whose inputs did not change skip clang-tidy (scripts/check/clang_tidy_cache.py), which takes most of a build's
    # time. CI names its cache in PLANA_CLANG_TIDY_CACHE_DIR; other builds share one per-user cache, which serves every
    # git worktree. Deleting that folder empties it.
    set(_plana_tidy_cache_dir "$ENV{PLANA_CLANG_TIDY_CACHE_DIR}")
    if(_plana_tidy_cache_dir STREQUAL "" AND "$ENV{CI}" STREQUAL "")
        if(WIN32)
            set(_plana_tidy_cache_dir "$ENV{LOCALAPPDATA}/PlanaEngine/clang-tidy-cache")
        else()
            set(_plana_tidy_cache_dir "$ENV{HOME}/.cache/plana/clang-tidy-cache")
        endif()
    endif()
    if(NOT _plana_tidy_cache_dir STREQUAL "")
        find_package(Python3 COMPONENTS Interpreter)
        if(Python3_Interpreter_FOUND)
            list(PREPEND CMAKE_CXX_CLANG_TIDY
                "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/scripts/check/clang_tidy_cache.py"
                "--cache-dir=${_plana_tidy_cache_dir}")
            message(STATUS "clang-tidy results are cached in ${_plana_tidy_cache_dir}")
        else()
            message(WARNING "Python 3 was not found; clang-tidy runs uncached.")
        endif()
    endif()
    unset(_plana_tidy_cache_dir)
endif()
if(PLANA_ENFORCE_STYLE AND PLANA_CLANG_TIDY_ON_COMPILE AND NOT PLANA_CLANG_TIDY_EXE)
    message(FATAL_ERROR
        "clang-tidy not found, so this build cannot check naming, casts and `auto`. Install clang-tidy 22 (Visual Studio "
        "\"C++ Clang tools\" component or pip install clang-tidy==22.1.8) and reconfigure, or configure with "
        "-DPLANA_CLANG_TIDY_ON_COMPILE=OFF to build without it.")
endif()

# Unified output directories for fast binary & DLL co-location on Windows
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")

# ------------------------------------------------------------------------------
# Windows executable resources (UTF-8 manifest + app icon)
# ------------------------------------------------------------------------------
# Every Plana executable treats std::string paths and argv as UTF-8. Windows hands narrow APIs the ANSI code page
# (e.g. CP949) unless the executable's manifest asks for UTF-8, so a Japanese file name failed to open or threw
# "No mapping for the Unicode character". The icon resource (cmake/windows/plana_icon.rc) gives each exe the engine
# icon in Explorer and the taskbar, and SDL reuses it for the window. Call this on each add_executable.
function(plana_add_windows_exe_resources Target)
    if(WIN32)
        target_sources(${Target} PRIVATE
            "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/cmake/windows/utf8_code_page.manifest"
            "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/cmake/windows/plana_icon.rc"
        )
    endif()
endfunction()

# ------------------------------------------------------------------------------
# Optimized hot modules in Debug
# ------------------------------------------------------------------------------
# Unoptimized code is ~20x slower in per-tick math (glm calls are not inlined): one MMD character with ~1100 joints
# and spring bones costs 21.6 ms of animation per 60 Hz tick in Debug, 0.97 ms with the optimizer on everywhere
# (Debug CRT, STL iterator checks and asserts kept) and 0.58 ms in Release. Targets marked with
# plana_optimize_in_debug keep every Debug check but compile with /O2 (-O2); plana_anim alone brings the tick to
# 1.3 ms. MSVC refuses /O2 together with /RTC1, so /Od /Ob0 /RTC1 leave the global Debug flags and come back per
# target through plana_compiler_options for every other target.
# Marked targets also get /Ob3 and GLM_FORCE_INLINE: a header function the optimizer leaves out of line is linked
# from whichever object file the linker meets first, usually an unoptimized one, which kept the tick at 8.6 ms.
# Physics, world, runtime, render and core are marked too, and the Jolt overlay port optimizes its Debug library:
# a Debug frame with 1000 moving boxes (headless, 1080p) went from 17.9 ms to 4.9 ms.
define_property(TARGET PROPERTY PLANA_OPTIMIZE_IN_DEBUG
    BRIEF_DOCS "Compile this target with optimization in Debug"
    FULL_DOCS "Set by plana_optimize_in_debug(); read by plana_compiler_options.")
if(MSVC)
    string(REGEX REPLACE "/RTC1|/Od|/Ob0" "" CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
endif()
function(plana_optimize_in_debug Target)
    set_target_properties(${Target} PROPERTIES PLANA_OPTIMIZE_IN_DEBUG ON)
endfunction()

if(PLANA_PRECOMPILED_HEADERS AND NOT PLANA_COMPILER_CACHE AND CMAKE_CXX_COMPILER_LAUNCHER MATCHES "sccache|ccache")
    message(FATAL_ERROR "PLANA_PRECOMPILED_HEADERS and a compiler cache launcher do not work together; turn one off.")
endif()
function(plana_precompile_world_header Target)
    if(PLANA_PRECOMPILED_HEADERS)
        target_precompile_headers(${Target} PRIVATE <plana/world/World.h>)
        if(PLANA_COMPILER_CACHE)
            set_target_properties(${Target} PROPERTIES CXX_COMPILER_LAUNCHER "${PLANA_SHOWINCLUDES_LAUNCHER}")
        endif()
    endif()
endfunction()

# C++ exceptions are off in engine, tools and games code (AGENTS.md rule `exception-boundary`): a failure is a
# core::Result, and a standard-library or third-party throw ends the process through the crash handler. Only test
# programs turn them on, for Catch2 (plana_enable_exceptions); they still link the exception-free engine libraries.
# CMake's default MSVC flags hold /EHsc, which each target's own /EHs-c- would override with a D9025 warning
# per file; plana_compiler_options alone picks the exception flags.
if(MSVC)
    string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
endif()
define_property(TARGET PROPERTY PLANA_CPP_EXCEPTIONS
    BRIEF_DOCS "Compile this target with C++ exceptions"
    FULL_DOCS "Set by plana_enable_exceptions() on test programs; read by plana_compiler_options.")
function(plana_enable_exceptions Target)
    set_target_properties(${Target} PROPERTIES PLANA_CPP_EXCEPTIONS ON)
    # clang-tidy in cl mode ignores the /EHsc of the compile command once -std:c++latest is on it.
    if(MSVC AND CMAKE_CXX_CLANG_TIDY)
        set_target_properties(${Target} PROPERTIES CXX_CLANG_TIDY "${CMAKE_CXX_CLANG_TIDY};--extra-arg=/EHsc")
    endif()
endfunction()

add_library(plana_compiler_options INTERFACE)
add_library(plana::compiler_options ALIAS plana_compiler_options)

target_compile_features(plana_compiler_options INTERFACE cxx_std_23)

target_compile_definitions(plana_compiler_options INTERFACE
    GLM_FORCE_RADIANS
    GLM_FORCE_DEPTH_ZERO_TO_ONE
    GLM_FORCE_EXPLICIT_CTOR
    $<$<AND:$<CONFIG:Debug>,$<BOOL:$<TARGET_PROPERTY:PLANA_OPTIMIZE_IN_DEBUG>>>:GLM_FORCE_INLINE>
    $<$<PLATFORM_ID:Windows>:WIN32_LEAN_AND_MEAN>
    $<$<PLATFORM_ID:Windows>:NOMINMAX>
    $<$<BOOL:${PLANA_HEADLESS_ONLY}>:PLANA_HEADLESS_ONLY=1>
    $<$<BOOL:${PLANA_ENABLE_TRACY}>:PLANA_ENABLE_TRACY=1>
)

if(MSVC)
    target_compile_options(plana_compiler_options INTERFACE
        /W4
        /permissive-
        /utf-8
        /Zc:__cplusplus
        $<$<CXX_COMPILER_ID:MSVC>:/Zc:preprocessor>
        # Without exceptions the MSVC standard library must not use them either (_HAS_EXCEPTIONS=0).
        $<IF:$<BOOL:$<TARGET_PROPERTY:PLANA_CPP_EXCEPTIONS>>,/EHsc,/EHs-c-;/D_HAS_EXCEPTIONS=0>
        $<$<BOOL:${PLANA_WARNINGS_AS_ERRORS}>:/WX>
        $<$<AND:$<CONFIG:Debug>,$<NOT:$<BOOL:$<TARGET_PROPERTY:PLANA_OPTIMIZE_IN_DEBUG>>>>:/Od;/Ob0;/RTC1>
        $<$<AND:$<CONFIG:Debug>,$<BOOL:$<TARGET_PROPERTY:PLANA_OPTIMIZE_IN_DEBUG>>>:/O2;/Ob3>
    )
else()
    target_compile_options(plana_compiler_options INTERFACE
        -Wall
        -Wextra
        -Wpedantic
        -Wshadow
        -Wconversion
        -Wsign-conversion
        -Wno-missing-field-initializers
        $<$<NOT:$<BOOL:$<TARGET_PROPERTY:PLANA_CPP_EXCEPTIONS>>>:-fno-exceptions>
        # GCC's -O2 flow analysis reports value-initialized aggregates holding std::string (e.g.
        # `RuntimeConfig Config{};`) as "may be used uninitialized"; a long-standing false positive.
        $<$<CXX_COMPILER_ID:GNU>:-Wno-maybe-uninitialized>
        $<$<BOOL:${PLANA_WARNINGS_AS_ERRORS}>:-Werror>
        $<$<AND:$<CONFIG:Debug>,$<BOOL:$<TARGET_PROPERTY:PLANA_OPTIMIZE_IN_DEBUG>>>:-O2>
    )
endif()

if(NOT PLANA_SANITIZER STREQUAL "")
    if(MSVC)
        message(FATAL_ERROR "PLANA_SANITIZER needs GCC or Clang (use a headless-sanitize-* preset on Linux).")
    endif()
    if(PLANA_SANITIZER STREQUAL "address")
        add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
        add_link_options(-fsanitize=address,undefined)
    elseif(PLANA_SANITIZER STREQUAL "thread")
        add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
        add_link_options(-fsanitize=thread)
    else()
        message(FATAL_ERROR "PLANA_SANITIZER is '${PLANA_SANITIZER}'; use empty, address or thread.")
    endif()
endif()

if(PLANA_ENABLE_COVERAGE)
    if(MSVC)
        message(FATAL_ERROR "PLANA_ENABLE_COVERAGE needs GCC or Clang.")
    endif()
    add_compile_options(--coverage)
    add_link_options(--coverage)
    add_compile_definitions(PLANA_COVERAGE=1)
endif()

# Mutation testing (Clang + Mull, CI only: scripts/ci/mutation_changed_lines.py). The Mull plugin plants mutants in
# Plana's own code (not third-party code), on the lines changed since a base commit (mull.yml gitDiffRef); clang's
# profile coverage lets mull-runner skip mutants no test reaches.
set(PLANA_MULL_PLUGIN "" CACHE FILEPATH "Mull IR frontend plugin; non-empty builds Plana targets for mutation testing")
if(NOT PLANA_MULL_PLUGIN STREQUAL "")
    if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        message(FATAL_ERROR "PLANA_MULL_PLUGIN needs Clang (use the headless-mutation preset).")
    endif()
    target_compile_options(plana_compiler_options INTERFACE
        "-fpass-plugin=${PLANA_MULL_PLUGIN}" -g -grecord-command-line -fprofile-instr-generate -fcoverage-mapping
    )
    target_link_options(plana_compiler_options INTERFACE -fprofile-instr-generate)
endif()

find_package(glm CONFIG REQUIRED)
find_package(Jolt CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(VulkanHeaders CONFIG REQUIRED)
find_package(volk CONFIG REQUIRED)
find_package(VulkanMemoryAllocator CONFIG REQUIRED)
if(NOT PLANA_SHIPPING)
    find_package(slang CONFIG REQUIRED)
endif()
find_package(lodepng CONFIG REQUIRED)
find_package(magic_enum CONFIG REQUIRED)
find_package(Opus CONFIG REQUIRED)
find_package(yoga CONFIG REQUIRED)
find_package(freetype CONFIG REQUIRED)
find_package(harfbuzz CONFIG REQUIRED)
find_package(recastnavigation CONFIG REQUIRED)

if(NOT PLANA_HEADLESS_ONLY)
    find_package(SDL3 CONFIG REQUIRED)
endif()

if(PLANA_ENABLE_TRACY)
    find_package(Tracy CONFIG REQUIRED)
endif()

if(PLANA_BUILD_COOKER)
    find_package(bc7enc CONFIG REQUIRED)
    find_package(directxtex CONFIG REQUIRED)
    find_package(fastgltf CONFIG REQUIRED)
    find_package(meshoptimizer CONFIG REQUIRED)
    find_package(ufbx CONFIG REQUIRED)
    find_package(Stb REQUIRED)
endif()

# Locate vcpkg-installed runtime assets (Validation Layers + the Slang SPIR-V optimizer)
set(_plana_vcpkg_prefix "")
if(DEFINED _VCPKG_INSTALLED_DIR AND DEFINED VCPKG_TARGET_TRIPLET)
    set(_plana_vcpkg_prefix "${_VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}")
elseif(DEFINED VCPKG_INSTALLED_DIR AND DEFINED VCPKG_TARGET_TRIPLET)
    set(_plana_vcpkg_prefix "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}")
endif()

set(PLANA_VCPKG_VALIDATION_LAYER_DIR "")
if(NOT "${_plana_vcpkg_prefix}" STREQUAL "")
    if(WIN32 AND EXISTS "${_plana_vcpkg_prefix}/bin/VkLayer_khronos_validation.json")
        file(TO_CMAKE_PATH "${_plana_vcpkg_prefix}/bin" PLANA_VCPKG_VALIDATION_LAYER_DIR)
    elseif(EXISTS "${_plana_vcpkg_prefix}/share/vulkan/explicit_layer.d/VkLayer_khronos_validation.json")
        file(TO_CMAKE_PATH "${_plana_vcpkg_prefix}/share/vulkan/explicit_layer.d"
             PLANA_VCPKG_VALIDATION_LAYER_DIR)
        # The vcpkg manifest names the library without a directory ("libVkLayer_khronos_validation.so"), so
        # the Vulkan loader can only dlopen it when <vcpkg>/lib is on LD_LIBRARY_PATH; otherwise the layer is
        # listed but vkCreateInstance fails. Stage a copy of the manifest that holds the absolute library path.
        file(GLOB _plana_vvl_libs
             "${_plana_vcpkg_prefix}/lib/libVkLayer_khronos_validation.so"
             "${_plana_vcpkg_prefix}/lib/libVkLayer_khronos_validation.dylib")
        if(_plana_vvl_libs)
            list(GET _plana_vvl_libs 0 _plana_vvl_lib)
            file(READ "${PLANA_VCPKG_VALIDATION_LAYER_DIR}/VkLayer_khronos_validation.json" _plana_vvl_manifest)
            string(JSON _plana_vvl_manifest SET "${_plana_vvl_manifest}" layer library_path "\"${_plana_vvl_lib}\"")
            set(PLANA_VCPKG_VALIDATION_LAYER_DIR "${CMAKE_BINARY_DIR}/vulkan_layers")
            file(WRITE "${PLANA_VCPKG_VALIDATION_LAYER_DIR}/VkLayer_khronos_validation.json"
                 "${_plana_vvl_manifest}")
            unset(_plana_vvl_lib)
            unset(_plana_vvl_manifest)
        endif()
        unset(_plana_vvl_libs)
    endif()

    # Shipping builds stage the copyright notice of every library a game links in <bin>/licenses/ (plana_cooker --package
    # joins them into the package's ThirdPartyNotices.txt), and no shader compiler: games read cooked SPIR-V. A library
    # counts as part of the game unless it is listed here, so a new one is never left out silently. Not in a game:
    # vcpkg-* build helpers and the libraries only plana_cooker links (the "cooker" feature of vcpkg.json and what
    # those need).
    if(PLANA_SHIPPING)
        set(_plana_cooker_ports bc7enc directx-headers directxmath directxtex fastgltf meshoptimizer simdjson simdutf stb ufbx)
        set(_plana_notice_dir "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/licenses")
        file(REMOVE_RECURSE "${_plana_notice_dir}")
        file(GLOB _plana_notices "${_plana_vcpkg_prefix}/share/*/copyright")
        foreach(_plana_notice IN LISTS _plana_notices)
            get_filename_component(_plana_port_dir "${_plana_notice}" DIRECTORY)
            get_filename_component(_plana_port "${_plana_port_dir}" NAME)
            if(NOT _plana_port MATCHES "^vcpkg-" AND NOT _plana_port IN_LIST _plana_cooker_ports)
                configure_file("${_plana_notice}" "${_plana_notice_dir}/${_plana_port}.txt" COPYONLY)
            endif()
        endforeach()
        unset(_plana_cooker_ports)
        unset(_plana_notice_dir)
        unset(_plana_notices)
        unset(_plana_port_dir)
        unset(_plana_port)
    endif()

    # vcpkg copies the DLLs plana.exe links beside it, but slang-compiler.dll loads slang-glslang.dll (the SPIR-V
    # optimizer) by name at run time. The rest of Slang is 120 MB no engine shader uses: slang-llvm.dll (CPU targets),
    # slang-standard-module-* and gfx.dll.
    if(WIN32 AND NOT PLANA_SHIPPING)
        file(COPY "${_plana_vcpkg_prefix}/bin/slang-glslang.dll" DESTINATION "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
    endif()
endif()
unset(_plana_vcpkg_prefix)

# Stage the engine shader folder (Slang sources, shader data files and their licenses; shipping builds, which compile
# no Slang, leave out the sources and pack the rest whole into the game's .pak) next to binaries for CWD-independent
# execution
file(MAKE_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/shaders")
file(GLOB _plana_engine_shaders
     "${CMAKE_SOURCE_DIR}/engine/render/shaders/*.dds"
     "${CMAKE_SOURCE_DIR}/engine/render/shaders/LICENSE.txt")
if(NOT PLANA_SHIPPING)
    file(GLOB _plana_engine_slang "${CMAKE_SOURCE_DIR}/engine/render/shaders/*.slang")
    list(APPEND _plana_engine_shaders ${_plana_engine_slang})
    unset(_plana_engine_slang)
endif()
if(_plana_engine_shaders)
    file(COPY ${_plana_engine_shaders} DESTINATION "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/shaders")
endif()
unset(_plana_engine_shaders)

# Shipping builds also stage the engine content, which plana_cooker --package reads there; development runs read the
# checkout's.
if(PLANA_SHIPPING)
    add_custom_target(plana_stage_engine_content ALL
        COMMAND "${CMAKE_COMMAND}"
            "-DPLANA_SOURCE=${CMAKE_SOURCE_DIR}/content"
            "-DPLANA_DESTINATION=${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/content"
            "-DPLANA_COOKED_EXTENSIONS=gltf,glb,vrm,bin,png,hdr,ies"
            -P "${CMAKE_SOURCE_DIR}/cmake/MirrorContent.cmake"
        COMMENT "Staging the engine content"
        VERBATIM
    )
endif()

add_subdirectory(engine/core)
add_subdirectory(engine/platform)
add_subdirectory(engine/asset)
add_subdirectory(engine/rhi)
add_subdirectory(engine/render)
add_subdirectory(engine/particles)
add_subdirectory(engine/world)
add_subdirectory(engine/physics)
add_subdirectory(engine/anim)
add_subdirectory(engine/cloth)
add_subdirectory(engine/audio)
add_subdirectory(engine/video)
add_subdirectory(engine/ui)
add_subdirectory(engine/navigation)
add_subdirectory(engine/ai)
add_subdirectory(engine/water)
add_subdirectory(engine/landscape)
add_subdirectory(engine/weather)
add_subdirectory(engine/net)
add_subdirectory(engine/gameplay)
add_subdirectory(engine/render_extract)
add_subdirectory(engine/runtime)
add_subdirectory(engine/launch)
add_subdirectory(tools/launcher)
if(NOT PLANA_SHIPPING)
    add_subdirectory(engine/agent)
endif()

if(NOT PLANA_SHIPPING)
    if(PLANA_BUILD_EDITOR)
        add_subdirectory(tools/editor)
    endif()
    add_subdirectory(tools/cli)
endif()
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PlanaCook.cmake")
if(PLANA_BUILD_COOKER)
    add_subdirectory(tools/cooker)
endif()

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PlanaGameProject.cmake")
plana_add_game_projects()
plana_write_game_project_registry()

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyModuleDag.cmake")

if(NOT PLANA_BUILD_EDITOR AND TARGET plana::editor)
    message(FATAL_ERROR "Builds with PLANA_BUILD_EDITOR=OFF (shipping included) must exclude the editor")
endif()

if(PLANA_BUILD_TESTS)
    enable_testing()
    find_package(Catch2 3 CONFIG REQUIRED)
    add_subdirectory(tests)
endif()
