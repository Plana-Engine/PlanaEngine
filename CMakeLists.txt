cmake_minimum_required(VERSION 3.25)

# ------------------------------------------------------------------------------
# Pre-project options & vcpkg toolchain/feature wiring
# (Must precede project() so vcpkg manifest mode picks up features cleanly)
# ------------------------------------------------------------------------------
option(PLANA_HEADLESS_ONLY "Build without windowing/GUI dependencies (SDL3)" OFF)
option(PLANA_BUILD_COOKER "Build offline glTF 2.0 and texture asset cooker" ON)
option(PLANA_ENABLE_TRACY "Enable Tracy CPU/GPU profiler instrumentation" OFF)
option(PLANA_BUILD_TESTS "Build PlanaEngine automated test suite" ON)
# Shipping game executables: games start through plana::launch, and the development tools (plana::agent,
# plana::devtools, plana::cli_lib, plana.exe) and tests are not built, so game code that reaches for them fails to link.
option(PLANA_SHIPPING "Build shipping game executables without agent, DevTools, CLI and tests" OFF)
if(PLANA_SHIPPING AND PLANA_BUILD_TESTS)
    message(FATAL_ERROR "PLANA_SHIPPING builds no tests (they link the development tools); set PLANA_BUILD_TESTS=OFF")
endif()
option(PLANA_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" ON)
option(PLANA_ENFORCE_STYLE "Enforce clang-tidy and clang-format coding style checks" ON)
# CI only: its build jobs compile without clang-tidy and separate clang-tidy jobs build the same objects with it in
# parallel (.github/workflows/ci.yml, scripts/ci/clang_tidy_shard.py). Local builds keep it ON.
option(PLANA_CLANG_TIDY_ON_COMPILE "Run clang-tidy on each C++ file as it compiles (needs PLANA_ENFORCE_STYLE)" ON)
# Sanitizer build (GCC/Clang only): empty = none, address = AddressSanitizer + UndefinedBehaviorSanitizer,
# thread = ThreadSanitizer. The two cannot share one build, so each has its own headless-sanitize-* preset.
set(PLANA_SANITIZER "" CACHE STRING "Sanitizer build: empty (none), address or thread")
set_property(CACHE PLANA_SANITIZER PROPERTY STRINGS "" address thread)
# Line coverage (GCC/Clang, gcov format). Linux CI turns it on for headless-debug and fails a pull request whose
# changed lines the tests do not run (scripts/ci/coverage.sh).
option(PLANA_ENABLE_COVERAGE "Instrument every target for gcov line coverage" OFF)

if(NOT PLANA_HEADLESS_ONLY)
    list(APPEND VCPKG_MANIFEST_FEATURES "window")
endif()
if(PLANA_BUILD_COOKER)
    list(APPEND VCPKG_MANIFEST_FEATURES "cooker")
endif()
if(PLANA_ENABLE_TRACY)
    list(APPEND VCPKG_MANIFEST_FEATURES "tracy")
endif()
if(VCPKG_MANIFEST_FEATURES)
    list(REMOVE_DUPLICATES VCPKG_MANIFEST_FEATURES)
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

# The resource compiler builds cmake/windows/plana_icon.rc (see plana_add_windows_exe_resources).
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
    if(CMAKE_CXX_COMPILER_LAUNCHER MATCHES "sccache|ccache")
        set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT "Embedded")
    else()
        set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT "ProgramDatabase")
    endif()
    # /DEBUG turns off unreferenced-code removal and identical-code folding; keep both on in optimized builds.
    add_link_options(
        $<$<CONFIG:Release,MinSizeRel>:/DEBUG>
        $<$<CONFIG:Release,MinSizeRel>:/OPT:REF>
        $<$<CONFIG:Release,MinSizeRel>:/OPT:ICF>
    )
endif()

# Localized MSVC (e.g. Korean VS): keep Ninja header deps independent of the console code page.
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/ShowIncludesLauncher.cmake")

# ------------------------------------------------------------------------------
# Automated Coding Style & Naming Enforcement (clang-tidy + clang-format)
# ------------------------------------------------------------------------------
set(_plana_llvm_hints "")
if(DEFINED ENV{VCINSTALLDIR})
    file(TO_CMAKE_PATH "$ENV{VCINSTALLDIR}/Tools/Llvm/x64/bin" _plana_vs_llvm)
    list(APPEND _plana_llvm_hints "${_plana_vs_llvm}")
    unset(_plana_vs_llvm)
endif()

# Override with -DPLANA_CLANG_FORMAT_EXE=<path>. The style check needs the pinned major version (CI: 22.1.3);
# other majors format differently, so cmake/CheckStyle.cmake skips the format part for them with a warning.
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
        list(APPEND _plana_tidy_args "--extra-arg=-Wno-unknown-warning-option")
    endif()
    set(CMAKE_CXX_CLANG_TIDY "${PLANA_CLANG_TIDY_EXE};${_plana_tidy_args}")
    unset(_plana_tidy_args)
    # Files whose inputs did not change skip clang-tidy (scripts/clang_tidy_cache.py), which takes most of a build's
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
                "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/scripts/clang_tidy_cache.py"
                "--cache-dir=${_plana_tidy_cache_dir}")
            message(STATUS "clang-tidy results are cached in ${_plana_tidy_cache_dir}")
        else()
            message(WARNING "Python 3 was not found; clang-tidy runs uncached.")
        endif()
    endif()
    unset(_plana_tidy_cache_dir)
endif()
if(PLANA_ENFORCE_STYLE AND PLANA_CLANG_TIDY_ON_COMPILE AND NOT PLANA_CLANG_TIDY_EXE)
    message(WARNING
        "clang-tidy not found; identifier naming (AGENTS.md rule `names`), C-style cast (google-readability-casting), and auto (rule `auto-when-obvious`) checks are "
        "skipped in this build. Install clang-tidy 22 (Visual Studio \"C++ Clang tools\" or pip install clang-tidy) "
        "and reconfigure.")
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

# ------------------------------------------------------------------------------
# Shared compiler settings interface target
# ------------------------------------------------------------------------------
add_library(plana_compiler_options INTERFACE)
add_library(plana::compiler_options ALIAS plana_compiler_options)

target_compile_features(plana_compiler_options INTERFACE cxx_std_23)

target_compile_definitions(plana_compiler_options INTERFACE
    GLM_FORCE_RADIANS
    GLM_FORCE_DEPTH_ZERO_TO_ONE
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
        # A local that hides a member or outer name, and implicit conversions that can change a value or its sign,
        # are easy for an agent to miss in review; spell such conversions with static_cast.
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

# Sanitizers apply to every target (tools and tests too) so instrumented libraries always link an instrumented
# executable. Runtime options and third-party suppressions are in the headless-sanitize-* test presets.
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
    # The crash handler flushes coverage counters before a crashing process dies (platform/src/CrashHandler.cpp).
    add_compile_definitions(PLANA_COVERAGE=1)
endif()

# Mutation testing (Clang + Mull, CI only: scripts/ci/mutation_changed_lines.py). The Mull plugin plants mutants in
# Plana's own code (not third-party code), on the lines the pull request changes (mull.yml gitDiffRef); clang's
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

# ------------------------------------------------------------------------------
# External Dependencies
# ------------------------------------------------------------------------------
find_package(glm CONFIG REQUIRED)
find_package(Jolt CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(VulkanHeaders CONFIG REQUIRED)
find_package(volk CONFIG REQUIRED)
find_package(VulkanMemoryAllocator CONFIG REQUIRED)
find_package(slang CONFIG REQUIRED)
find_package(lodepng CONFIG REQUIRED)
find_package(magic_enum CONFIG REQUIRED)
find_package(Opus CONFIG REQUIRED)
find_package(yoga CONFIG REQUIRED)
find_package(freetype CONFIG REQUIRED)
find_package(harfbuzz CONFIG REQUIRED)
find_package(recastnavigation CONFIG REQUIRED)

if(NOT PLANA_HEADLESS_ONLY)
    find_package(SDL3 CONFIG REQUIRED)
    find_package(imgui CONFIG REQUIRED)
endif()

if(PLANA_ENABLE_TRACY)
    find_package(Tracy CONFIG REQUIRED)
endif()

if(PLANA_BUILD_COOKER)
    find_package(directxtex CONFIG REQUIRED)
    find_package(fastgltf CONFIG REQUIRED)
    find_package(meshoptimizer CONFIG REQUIRED)
    find_package(Stb REQUIRED)
endif()

# Locate vcpkg-installed runtime assets (Validation Layers + Slang standard modules & plugins)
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

    # Shipping builds stage every library's copyright notice in <bin>/licenses/third_party/ for the game package
    # (plana_cooker --package), and no shader compiler: they read cooked SPIR-V.
    if(PLANA_SHIPPING)
        file(GLOB _plana_notices "${_plana_vcpkg_prefix}/share/*/copyright")
        foreach(_plana_notice IN LISTS _plana_notices)
            get_filename_component(_plana_port_dir "${_plana_notice}" DIRECTORY)
            get_filename_component(_plana_port "${_plana_port_dir}" NAME)
            configure_file("${_plana_notice}" "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/licenses/third_party/${_plana_port}.txt"
                           COPYONLY)
        endforeach()
        unset(_plana_notices)
        unset(_plana_port_dir)
        unset(_plana_port)
        # The Visual C++ runtime DLLs go beside the executables (Microsoft allows this app-local copy), so the game
        # package also starts on a PC without Visual Studio or its redistributable installed. The OpenMP runtime
        # (vcomp140.dll) too: vcpkg's DirectXTex.dll imports it.
        if(MSVC)
            set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP TRUE)
            set(CMAKE_INSTALL_OPENMP_LIBRARIES TRUE)
            include(InstallRequiredSystemLibraries)
            if(NOT CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS)
                message(FATAL_ERROR "PLANA_SHIPPING: InstallRequiredSystemLibraries found no Visual C++ runtime DLLs")
            endif()
            file(COPY ${CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS} DESTINATION "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
        endif()
    endif()

    # Stage Slang standard modules and dynamic compiler plugins beside runtime executables
    set(_plana_slang_runtime_dir "${_plana_vcpkg_prefix}/lib")
    if(WIN32)
        set(_plana_slang_runtime_dir "${_plana_vcpkg_prefix}/bin")
    endif()

    if(EXISTS "${_plana_slang_runtime_dir}" AND NOT PLANA_SHIPPING)
        file(MAKE_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
        file(GLOB _plana_slang_dirs LIST_DIRECTORIES true
             "${_plana_slang_runtime_dir}/slang-standard-module-*")
        foreach(_slang_mod_dir IN LISTS _plana_slang_dirs)
            if(IS_DIRECTORY "${_slang_mod_dir}")
                file(COPY "${_slang_mod_dir}" DESTINATION "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
            endif()
        endforeach()

        file(GLOB _plana_slang_files LIST_DIRECTORIES false
             "${_plana_slang_runtime_dir}/*.slang"
             "${_plana_slang_runtime_dir}/slang*.dll"
             "${_plana_slang_runtime_dir}/gfx.dll")
        if(_plana_slang_files)
            file(COPY ${_plana_slang_files} DESTINATION "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
        endif()
    endif()
endif()
unset(_plana_vcpkg_prefix)

# Stage engine Slang shader sources (and, in shipping builds, declarative content) next to binaries for
# CWD-independent execution
file(MAKE_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/shaders")
file(GLOB _plana_engine_shaders "${CMAKE_SOURCE_DIR}/engine/render/shaders/*.slang"
     "${CMAKE_SOURCE_DIR}/engine/render/shaders/*.dds")
if(_plana_engine_shaders)
    file(COPY ${_plana_engine_shaders} DESTINATION "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/shaders")
endif()
unset(_plana_engine_shaders)

# Only PLANA_SHIPPING builds copy content/ to <bin>/content, which plana_cooker --package reads. Development builds
# read the source content/ (the VFS mounts the checkout above <bin>/content).
set(_plana_staged_content "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/content")
# Mirror, not just copy: file(COPY) never deletes, so content moved or removed in the source tree would linger in
# <bin>/content and show up through the VFS overlay (e.g. duplicate scenes in "Load Scene"). Prune staged files whose
# source is gone, also in a copy an older development configure left; cooked/ is skipped because the cooker writes it.
if(EXISTS "${_plana_staged_content}")
    file(GLOB_RECURSE _plana_staged_files RELATIVE "${_plana_staged_content}" "${_plana_staged_content}/*")
    foreach(_plana_staged_rel IN LISTS _plana_staged_files)
        if(NOT _plana_staged_rel MATCHES "^cooked/" AND NOT EXISTS "${CMAKE_SOURCE_DIR}/content/${_plana_staged_rel}")
            file(REMOVE "${_plana_staged_content}/${_plana_staged_rel}")
        endif()
    endforeach()
    unset(_plana_staged_files)
    unset(_plana_staged_rel)
endif()
unset(_plana_staged_content)
if(PLANA_SHIPPING AND EXISTS "${CMAKE_SOURCE_DIR}/content")
    # Shipping builds cook their own compressed textures (tools/cooker/CMakeLists.txt) into <bin>/content/cooked.
    file(COPY "${CMAKE_SOURCE_DIR}/content" DESTINATION "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}" PATTERN "cooked" EXCLUDE)
endif()

# ------------------------------------------------------------------------------
# Engine Modules (Strict one-way dependency DAG)
# ------------------------------------------------------------------------------
add_subdirectory(engine/core)
add_subdirectory(engine/platform)
add_subdirectory(engine/asset)
add_subdirectory(engine/rhi)
add_subdirectory(engine/render)
add_subdirectory(engine/world)
add_subdirectory(engine/particles)
add_subdirectory(engine/physics)
add_subdirectory(engine/anim)
add_subdirectory(engine/audio)
add_subdirectory(engine/ui)
add_subdirectory(engine/character)
add_subdirectory(engine/ai)
add_subdirectory(engine/gameplay)
add_subdirectory(engine/render_extract)
add_subdirectory(engine/runtime)
add_subdirectory(engine/launch)
if(NOT PLANA_SHIPPING)
    add_subdirectory(engine/agent)
endif()

# ------------------------------------------------------------------------------
# Tools & Samples
# ------------------------------------------------------------------------------
if(NOT PLANA_SHIPPING)
    if(NOT PLANA_HEADLESS_ONLY)
        add_subdirectory(tools/devtools)
    endif()
    add_subdirectory(tools/cli)
endif()
if(PLANA_BUILD_COOKER)
    add_subdirectory(tools/cooker)
endif()

# Content-layer game projects: every games/*/ directory with a
# plana_project.json descriptor (cmake/PlanaGameProject.cmake).
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PlanaGameProject.cmake")
plana_add_game_projects()
plana_write_game_project_registry()

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyModuleDag.cmake")

# ------------------------------------------------------------------------------
# Automated Verification Suite
# ------------------------------------------------------------------------------
if(PLANA_BUILD_TESTS)
    enable_testing()
    find_package(Catch2 3 CONFIG REQUIRED)
    add_subdirectory(tests)
endif()
