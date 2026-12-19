# The one list of which engine modules each target may depend on (docs/ARCHITECTURE.md 2.1 shows the same sets,
# checked below). Three layers keep code, this list and the doc in step:
#   1. Every module links PRIVATE by default and PUBLIC only what its public headers include, so the compiler
#      refuses an #include from a module the target does not link (the header is not on its include path).
#   2. Each engine/tools target must link exactly the modules listed here (existing targets only; planned ones
#      such as plana::net are skipped until they exist), so this list is the real dependency graph.
#   3. The 2.1 table must list the same dependencies for every target here, and the section 2 Mermaid diagram must
#      include a node for every module in the 2.1 table (core is omitted there by design).
# Content-layer targets (games/*) may link a subset of their list; see the end of this file.

# "<target>|<dependency> <dependency> ..." in layer order: a target lists only entries above it (checked), so the
# graph has no cycles. The 2.1 table's dependency cells stay ASCII (CMake regex reads bytes).
set(_plana_module_dependencies
    "plana::core|"
    "plana::platform|core"
    "plana::asset|core platform"
    "plana::rhi|core platform"
    "plana::render|core platform asset rhi"
    "plana::world|core platform"
    "plana::particles|core platform world"
    "plana::physics|core platform asset world"
    "plana::anim|core platform asset world"
    "plana::audio|core platform asset"
    "plana::video|core asset"
    "plana::ui|core world"
    "plana::character|core platform asset world physics anim"
    "plana::navigation|core world physics"
    "plana::ai|core platform world physics navigation"
    "plana::net|core platform world"
    "plana::gameplay|core platform asset world particles physics anim navigation ai"
    "plana::render_extract|core platform asset render world particles physics anim"
    "plana::runtime|core platform asset rhi render world particles physics anim character audio video gameplay render_extract ui navigation ai net"
    "plana::launch|core runtime"
    "plana::agent|core platform render world render_extract runtime"
    "plana::cooker_lib|core platform asset"
    "plana::editor|core platform asset rhi render world physics anim ui gameplay render_extract runtime agent"
    "plana::cli_lib|core platform rhi render audio runtime launch agent editor"
)

function(_plana_linked_modules TARGET_NAME OUT_VAR)
    set(_raw_links "")
    foreach(_property IN ITEMS LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
        get_target_property(_links "${TARGET_NAME}" ${_property})
        if(_links)
            list(APPEND _raw_links ${_links})
        endif()
    endforeach()

    string(JOIN ";" _joined_links ${_raw_links})
    string(REGEX MATCHALL "plana(::|_)[A-Za-z0-9_]+" _plana_tokens "${_joined_links}")

    set(_linked "")
    foreach(_tok IN LISTS _plana_tokens)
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
                "Module DAG violation: target '${TARGET_NAME}' links forbidden engine module "
                "'${_module}'. Allowed engine dependencies: [${_allowed_str}]")
        endif()
    endforeach()
endfunction()

set(_plana_module_table_targets "")
foreach(_entry IN LISTS _plana_module_dependencies)
    string(REPLACE "|" ";" _parts "${_entry}")
    list(GET _parts 0 _target)
    list(LENGTH _parts _part_count)
    set(_allowed "")
    if(_part_count GREATER 1)
        list(GET _parts 1 _names)
        string(REPLACE " " ";" _names "${_names}")
        foreach(_name IN LISTS _names)
            list(APPEND _allowed "plana::${_name}")
        endforeach()
    endif()
    foreach(_module IN LISTS _allowed)
        if(NOT "${_module}" IN_LIST _plana_module_table_targets)
            message(FATAL_ERROR
                "cmake/VerifyModuleDag.cmake: '${_target}' lists '${_module}', which is not listed above it. "
                "Dependencies point only to earlier entries, so the graph has no cycles.")
        endif()
    endforeach()
    string(REPLACE "::" "_" _key "${_target}")
    set(_plana_allowed_${_key} "${_allowed}")
    list(APPEND _plana_module_table_targets "${_target}")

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
        if(NOT "${_module}" IN_LIST _expected)
            message(FATAL_ERROR
                "Module DAG violation: '${_target}' links '${_module}', which cmake/VerifyModuleDag.cmake does not "
                "allow. Either drop the link or, if the dependency is right for the layering, add it to the list in "
                "cmake/VerifyModuleDag.cmake and to the docs/ARCHITECTURE.md 2.1 table.")
        endif()
    endforeach()
    foreach(_module IN LISTS _expected)
        if(NOT "${_module}" IN_LIST _linked)
            message(FATAL_ERROR
                "Module DAG drift: cmake/VerifyModuleDag.cmake lets '${_target}' depend on '${_module}', but it does "
                "not link it. Remove it from the list and from the docs/ARCHITECTURE.md 2.1 table.")
        endif()
    endforeach()
endforeach()

set(_plana_architecture_doc "${CMAKE_SOURCE_DIR}/docs/ARCHITECTURE.md")
file(STRINGS "${_plana_architecture_doc}" _plana_table_rows REGEX "^\\| `plana::[a-z_]+` \\|")
set(_plana_documented_targets "")
foreach(_row IN LISTS _plana_table_rows)
    string(REGEX MATCH "^\\| `(plana::[a-z_]+)` \\|[^|]*\\|([^|]*)\\|" _match "${_row}")
    set(_target "${CMAKE_MATCH_1}")
    if(NOT _target IN_LIST _plana_module_table_targets)
        message(FATAL_ERROR
            "docs/ARCHITECTURE.md 2.1 lists '${_target}', which cmake/VerifyModuleDag.cmake does not know.")
    endif()
    string(REGEX MATCHALL "`[a-z_]+`" _documented_names "${CMAKE_MATCH_2}")
    set(_documented "")
    foreach(_name IN LISTS _documented_names)
        string(REPLACE "`" "" _name "${_name}")
        list(APPEND _documented "plana::${_name}")
    endforeach()
    string(REPLACE "::" "_" _key "${_target}")
    set(_listed "${_plana_allowed_${_key}}")
    list(SORT _documented)
    list(SORT _listed)
    if(NOT "${_documented}" STREQUAL "${_listed}")
        message(FATAL_ERROR
            "docs/ARCHITECTURE.md 2.1 row '${_target}' lists [${_documented}], but cmake/VerifyModuleDag.cmake "
            "allows [${_listed}]. Make them the same.")
    endif()
    list(APPEND _plana_documented_targets "${_target}")
endforeach()
foreach(_target IN LISTS _plana_module_table_targets)
    if(TARGET "${_target}" AND NOT _target IN_LIST _plana_documented_targets)
        message(FATAL_ERROR "docs/ARCHITECTURE.md 2.1 has no row for '${_target}'.")
    endif()
endforeach()

file(STRINGS "${_plana_architecture_doc}" _plana_mermaid_nodes REGEX "^[ \t]+[A-Za-z0-9_]+\\[\"[a-z0-9_]+\"\\]$")
set(_plana_diagram_modules "core")
foreach(_node_line IN LISTS _plana_mermaid_nodes)
    string(REGEX REPLACE "^.*\\[\"([a-z0-9_]+)\"\\].*$" "\\1" _diagram_module "${_node_line}")
    list(APPEND _plana_diagram_modules "${_diagram_module}")
endforeach()
foreach(_target IN LISTS _plana_documented_targets)
    string(REGEX REPLACE "^plana::|_lib$" "" _diagram_module "${_target}")
    if(NOT _diagram_module IN_LIST _plana_diagram_modules)
        message(FATAL_ERROR
            "docs/ARCHITECTURE.md section 2 Mermaid diagram has no node [\"${_diagram_module}\"] for '${_target}'.")
    endif()
endforeach()
foreach(_diagram_module IN LISTS _plana_diagram_modules)
    if(_diagram_module STREQUAL "core")
        continue()
    endif()
    if(NOT "plana::${_diagram_module}" IN_LIST _plana_documented_targets
       AND NOT "plana::${_diagram_module}_lib" IN_LIST _plana_documented_targets)
        message(FATAL_ERROR
            "docs/ARCHITECTURE.md section 2 Mermaid diagram lists [\"${_diagram_module}\"], which is not in the 2.1 table.")
    endif()
endforeach()

get_property(_plana_game_projects GLOBAL PROPERTY PLANA_GAME_PROJECTS)
foreach(_plana_project IN LISTS _plana_game_projects)
    get_property(_plana_module GLOBAL PROPERTY PLANA_GAME_PROJECT_${_plana_project}_module_target)
    get_property(_plana_exe GLOBAL PROPERTY PLANA_GAME_PROJECT_${_plana_project}_executable)
    string(REGEX REPLACE "^plana_" "plana::" _plana_module_canonical "${_plana_module}")
    _plana_assert_allowed_deps(${_plana_module} plana::gameplay)
    _plana_assert_allowed_deps(${_plana_exe} ${_plana_module_canonical} plana::cli_lib plana::launch)
endforeach()

set(_plana_game_include_modules gameplay games)
foreach(_module IN LISTS _plana_allowed_plana_gameplay)
    string(REGEX REPLACE "^plana::" "" _module "${_module}")
    list(APPEND _plana_game_include_modules "${_module}")
endforeach()
file(GLOB_RECURSE _plana_game_sources CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/games/*.h"
    "${CMAKE_SOURCE_DIR}/games/*.hpp"
    "${CMAKE_SOURCE_DIR}/games/*.cpp"
)
foreach(_path IN LISTS _plana_game_sources)
    file(STRINGS "${_path}" _plana_include_lines REGEX "^[ \t]*#[ \t]*include[ \t]*[<\"]plana/[a-z_]+/")
    foreach(_line IN LISTS _plana_include_lines)
        string(REGEX MATCH "plana/([a-z_]+)/" _ "${_line}")
        if(NOT CMAKE_MATCH_1 IN_LIST _plana_game_include_modules)
            file(RELATIVE_PATH _relative "${CMAKE_SOURCE_DIR}" "${_path}")
            string(JOIN ", " _allowed_str ${_plana_game_include_modules})
            message(FATAL_ERROR
                "Module DAG violation: ${_relative} includes a plana::${CMAKE_MATCH_1} header. Game code may include "
                "only [${_allowed_str}] (plana::gameplay's list in cmake/VerifyModuleDag.cmake).")
        endif()
    endforeach()
endforeach()
