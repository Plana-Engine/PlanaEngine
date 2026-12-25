# PLANA_COMPILER_CACHE (PC builds, scripts/dev/build.ps1): ccache keeps every compiled object in build/compiler_cache of the
# main checkout, so an object any worktree of this PC compiled is copied instead of compiled again.
#
# Two things make an object of one worktree right for another:
# - base_dir and hash_dir=false: ccache compares paths inside the checkout as relative ones. A compile definition that
#   holds an absolute path still differs, so give it to the one source file that reads it.
# - -pathmap: debug info and __FILE__ name the main checkout, never the worktree that happened to compile the object
#   (it may be gone, and a crash callstack would send its reader there). The option differs per worktree and the object
#   does not, so ccache leaves it out of its key.
# Precompiled-header targets compile without ccache, which cannot store them (plana_precompile_world_header).
#
# Include after ShowIncludesLauncher.cmake: ccache reads header dependencies from cl's /showIncludes lines, so the
# launcher that makes them ASCII runs between ccache and cl.

if(NOT PLANA_COMPILER_CACHE)
    return()
endif()
if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "MSVC" OR NOT CMAKE_GENERATOR MATCHES "Ninja")
    message(FATAL_ERROR "PLANA_COMPILER_CACHE works with MSVC and Ninja only.")
endif()
if(PLANA_SHOWINCLUDES_LAUNCHER MATCHES " ")
    message(FATAL_ERROR "PLANA_COMPILER_CACHE needs a build folder without spaces: ${PLANA_SHOWINCLUDES_LAUNCHER}")
endif()

find_program(PLANA_CCACHE ccache REQUIRED)
find_package(Git REQUIRED)
execute_process(
    COMMAND "${GIT_EXECUTABLE}" rev-parse --path-format=absolute --git-common-dir
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    OUTPUT_VARIABLE _plana_git_directory
    OUTPUT_STRIP_TRAILING_WHITESPACE
    COMMAND_ERROR_IS_FATAL ANY
)
get_filename_component(_plana_main_checkout "${_plana_git_directory}" DIRECTORY)

set(CMAKE_CXX_COMPILER_LAUNCHER
    "${PLANA_CCACHE}"
    "cache_dir=${_plana_main_checkout}/build/compiler_cache"
    "max_size=5G"
    "base_dir=${CMAKE_SOURCE_DIR}"
    "hash_dir=false"
    "depend_mode=true"
    "ignore_options=-pathmap:*"
)
if(PLANA_SHOWINCLUDES_LAUNCHER)
    list(APPEND CMAKE_CXX_COMPILER_LAUNCHER "prefix_command=${PLANA_SHOWINCLUDES_LAUNCHER}")
endif()

file(TO_NATIVE_PATH "${CMAKE_SOURCE_DIR}" _plana_this_checkout_native)
file(TO_NATIVE_PATH "${_plana_main_checkout}" _plana_main_checkout_native)
# With a slash, clang-tidy would read -pathmap as a file name.
add_compile_options(/experimental:deterministic "-pathmap:${_plana_this_checkout_native}=${_plana_main_checkout_native}")
unset(_plana_git_directory)
unset(_plana_main_checkout)
unset(_plana_this_checkout_native)
unset(_plana_main_checkout_native)
