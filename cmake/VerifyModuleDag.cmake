# Checks that the targets link what cmake/ModuleDependencies.cmake lists. Three layers keep code, list and doc in step:
#   1. Every module links PRIVATE by default and PUBLIC only what its public headers include, so the compiler
#      refuses an #include from a module the target does not link (the header is not on its include path).
#   2. Each engine/tools target must link exactly the modules listed there (existing targets only; planned ones
#      such as plana::net are skipped until they exist), so the list is the real dependency graph.
#   3. cmake/CheckArchitecture.cmake compares docs/ARCHITECTURE.md with the list, also in a docs-only change.
# Content-layer targets (games/*) may link a subset of their list; see the end of this file. No engine module, tool or
# other game may link a game module.

include("${CMAKE_CURRENT_LIST_DIR}/ModuleDependencies.cmake")

get_property(_plana_game_projects GLOBAL PROPERTY PLANA_GAME_PROJECTS)
set(_plana_game_modules "")
foreach(_plana_project IN LISTS _plana_game_projects)
    get_property(_plana_module GLOBAL PROPERTY PLANA_GAME_PROJECT_${_plana_project}_module_target)
    list(APPEND _plana_game_modules "${_plana_module}")
endforeach()

# The plana::<module> names TARGET_NAME links; a game module goes by its target name (plana_<game>_lib).
function(_plana_linked_modules TARGET_NAME OUT_VAR)
    set(_raw_links "")
    foreach(_property IN ITEMS LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
        get_target_property(_links "${TARGET_NAME}" ${_property})
        if(_links)
            list(APPEND _raw_links ${_links})
        endif()
    endforeach()

    string(JOIN ";" _joined_links ${_raw_links})
    string(REGEX MATCHALL "plana(::[A-Za-z0-9_]+)+|plana_[A-Za-z0-9_]+" _plana_tokens "${_joined_links}")

    set(_linked "")
    foreach(_tok IN LISTS _plana_tokens)
        set(_real_target "${_tok}")
        if(TARGET "${_tok}")
            get_target_property(_aliased "${_tok}" ALIASED_TARGET)
            if(_aliased)
                set(_real_target "${_aliased}")
            endif()
        endif()
        if("${_real_target}" IN_LIST _plana_game_modules)
            list(APPEND _linked "${_real_target}")
            continue()
        endif()
        if(_tok STREQUAL "plana_editor_lib")
            set(_canonical "plana::editor")
        else()
            string(REGEX REPLACE "^plana_" "plana::" _canonical "${_tok}")
        endif()
        if(NOT _canonical STREQUAL "plana::compiler_options" AND TARGET "${_canonical}")
            list(APPEND _linked "${_canonical}")
        endif()
    endforeach()
    list(REMOVE_DUPLICATES _linked)
    set(${OUT_VAR} "${_linked}" PARENT_SCOPE)
endfunction()

function(_plana_assert_allowed_deps TARGET_NAME)
    if(NOT TARGET "${TARGET_NAME}")
        return()
    endif()
    _plana_linked_modules("${TARGET_NAME}" _linked)
    foreach(_module IN LISTS _linked)
        if(NOT "${_module}" IN_LIST ARGN)
            string(JOIN ", " _allowed_str ${ARGN})
            message(FATAL_ERROR
                "Module DAG violation: target '${TARGET_NAME}' links forbidden module "
                "'${_module}'. Allowed dependencies: [${_allowed_str}]")
        endif()
    endforeach()
endfunction()

set(_plana_earlier_targets "")
foreach(_target IN LISTS PLANA_MODULE_TARGETS)
    plana_module_dependencies(_allowed "${_target}")
    foreach(_module IN LISTS _allowed)
        if(NOT "${_module}" IN_LIST _plana_earlier_targets)
            message(FATAL_ERROR
                "cmake/ModuleDependencies.cmake: '${_target}' lists '${_module}', which is not listed above it. "
                "Dependencies point only to earlier entries, so the graph has no cycles.")
        endif()
    endforeach()
    list(APPEND _plana_earlier_targets "${_target}")

    if(NOT TARGET "${_target}")
        continue()
    endif()
    _plana_linked_modules("${_target}" _linked)
    set(_expected "")
    foreach(_module IN LISTS _allowed)
        if(TARGET "${_module}")
            list(APPEND _expected "${_module}")
        endif()
    endforeach()
    foreach(_module IN LISTS _linked)
        if("${_module}" IN_LIST _plana_game_modules)
            message(FATAL_ERROR
                "Module DAG violation: '${_target}' links the game module '${_module}'. Games depend on the engine, never "
                "the other way: move what both need into the engine, or keep it in the game.")
        endif()
        if(NOT "${_module}" IN_LIST _expected)
            message(FATAL_ERROR
                "Module DAG violation: '${_target}' links '${_module}', which cmake/ModuleDependencies.cmake does not "
                "allow. Either drop the link or, if the dependency is right for the layering, add it to the list in "
                "cmake/ModuleDependencies.cmake and to the docs/ARCHITECTURE.md 2.1 table.")
        endif()
    endforeach()
    foreach(_module IN LISTS _expected)
        if(NOT "${_module}" IN_LIST _linked)
            message(FATAL_ERROR
                "Module DAG drift: cmake/ModuleDependencies.cmake lets '${_target}' depend on '${_module}', but it does "
                "not link it. Remove it from the list and from the docs/ARCHITECTURE.md 2.1 table.")
        endif()
    endforeach()
endforeach()

foreach(_plana_project IN LISTS _plana_game_projects)
    get_property(_plana_module GLOBAL PROPERTY PLANA_GAME_PROJECT_${_plana_project}_module_target)
    get_property(_plana_exe GLOBAL PROPERTY PLANA_GAME_PROJECT_${_plana_project}_executable)
    _plana_assert_allowed_deps(${_plana_module} plana::gameplay)
    _plana_assert_allowed_deps(${_plana_exe} ${_plana_module} plana::cli_lib plana::launch)
endforeach()

set(_plana_game_include_modules gameplay games)
plana_module_dependencies(_plana_gameplay_dependencies plana::gameplay)
foreach(_module IN LISTS _plana_gameplay_dependencies)
    string(REGEX REPLACE "^plana::" "" _module "${_module}")
    list(APPEND _plana_game_include_modules "${_module}")
endforeach()
file(GLOB_RECURSE _plana_game_sources CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/games/*.h"
    "${CMAKE_SOURCE_DIR}/games/*.hpp"
    "${CMAKE_SOURCE_DIR}/games/*.cpp"
)
foreach(_path IN LISTS _plana_game_sources)
    file(STRINGS "${_path}" _plana_path_text REGEX "^[ \t]*#[ \t]*include[ \t]*[<\"]plana/core/PathText\\.h")
    if(_plana_path_text)
        file(RELATIVE_PATH _relative "${CMAKE_SOURCE_DIR}" "${_path}")
        message(FATAL_ERROR
            "${_relative} includes plana/core/PathText.h. Game code names an asset with a literal "
            "(MeshPath(\"engine://...\")) or puts the name of one of its own together with AssetPath::InGame, so that "
            "packages hold every asset the game loads.")
    endif()
    file(STRINGS "${_path}" _plana_include_lines REGEX "^[ \t]*#[ \t]*include[ \t]*[<\"]plana/[a-z_]+/")
    foreach(_line IN LISTS _plana_include_lines)
        string(REGEX MATCH "plana/([a-z_]+)/" _ "${_line}")
        if(NOT CMAKE_MATCH_1 IN_LIST _plana_game_include_modules)
            file(RELATIVE_PATH _relative "${CMAKE_SOURCE_DIR}" "${_path}")
            string(JOIN ", " _allowed_str ${_plana_game_include_modules})
            message(FATAL_ERROR
                "Module DAG violation: ${_relative} includes a plana::${CMAKE_MATCH_1} header. Game code may include "
                "only [${_allowed_str}] (plana::gameplay's list in cmake/ModuleDependencies.cmake).")
        endif()
    endforeach()
endforeach()
