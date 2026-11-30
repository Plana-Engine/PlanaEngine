# Content-layer game / sample projects (samples/*, games/*).
#
# Every project directory holds a `plana_project.json` descriptor, the single source of truth for:
#   - the executable CMake builds for it (main() is generated from cmake/templates/GameMain.cpp.in),
#   - the content-layer module DAG check (cmake/VerifyModuleDag.cmake),
#   - the build registry `<bin>/projects.json` read by scripts/launcher.ps1 and AI agents.
#
# A project's CMakeLists.txt defines its IGameModule STATIC library and then calls
# `plana_add_game_project()`; the top-level CMakeLists.txt discovers project directories with
# `plana_add_game_projects()`, so adding a game never requires editing engine or launcher files.

set(PLANA_GAME_PROJECT_SCHEMA_VERSION 1)
set(_PLANA_GAME_MAIN_TEMPLATE "${CMAKE_CURRENT_LIST_DIR}/templates/GameMain.cpp.in")

function(_plana_game_project_get OUT_VAR JSON_TEXT DESCRIPTOR KEY)
    string(JSON _value ERROR_VARIABLE _err GET "${JSON_TEXT}" "${KEY}")
    if(_err OR "${_value}" STREQUAL "")
        message(FATAL_ERROR "${DESCRIPTOR}: missing or empty required key '${KEY}'")
    endif()
    set(${OUT_VAR} "${_value}" PARENT_SCOPE)
endfunction()

# Encodes a CMake string as a JSON string literal (quotes included).
function(_plana_json_quote OUT_VAR VALUE)
    string(REPLACE "\\" "\\\\" _escaped "${VALUE}")
    string(REPLACE "\"" "\\\"" _escaped "${_escaped}")
    set(${OUT_VAR} "\"${_escaped}\"" PARENT_SCOPE)
endfunction()

# Discovers and adds every samples/*/plana_project.json and games/*/plana_project.json directory.
function(plana_add_game_projects)
    file(GLOB _descriptors CONFIGURE_DEPENDS
        "${CMAKE_SOURCE_DIR}/samples/*/plana_project.json"
        "${CMAKE_SOURCE_DIR}/games/*/plana_project.json"
    )
    list(SORT _descriptors)
    foreach(_descriptor IN LISTS _descriptors)
        get_filename_component(_project_dir "${_descriptor}" DIRECTORY)
        add_subdirectory("${_project_dir}")
    endforeach()
endfunction()

# Reads ./plana_project.json, generates main() and adds the project's game executable.
function(plana_add_game_project)
    set(_descriptor "${CMAKE_CURRENT_SOURCE_DIR}/plana_project.json")
    if(NOT EXISTS "${_descriptor}")
        message(FATAL_ERROR "plana_add_game_project(): '${_descriptor}' not found")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_descriptor}")
    file(RELATIVE_PATH _descriptor_rel "${CMAKE_SOURCE_DIR}" "${_descriptor}")
    file(READ "${_descriptor}" _json)

    _plana_game_project_get(_schema "${_json}" "${_descriptor_rel}" schema_version)
    if(NOT _schema EQUAL PLANA_GAME_PROJECT_SCHEMA_VERSION)
        message(FATAL_ERROR
            "${_descriptor_rel}: unsupported schema_version ${_schema} "
            "(expected ${PLANA_GAME_PROJECT_SCHEMA_VERSION})")
    endif()
    set(_keys name display_name kind executable game_module module_target module_header module_class default_scene)
    foreach(_key IN LISTS _keys)
        _plana_game_project_get(_${_key} "${_json}" "${_descriptor_rel}" ${_key})
    endforeach()
    string(JSON _description ERROR_VARIABLE _desc_err GET "${_json}" description)
    if(_desc_err)
        set(_description "")
    endif()

    get_filename_component(_dir_name "${CMAKE_CURRENT_SOURCE_DIR}" NAME)
    if(NOT _name STREQUAL _dir_name)
        message(FATAL_ERROR "${_descriptor_rel}: 'name' (${_name}) must match its directory name (${_dir_name})")
    endif()
    if(NOT _kind MATCHES "^(sample|game)$")
        message(FATAL_ERROR "${_descriptor_rel}: 'kind' must be \"sample\" or \"game\" (got \"${_kind}\")")
    endif()
    if(NOT TARGET "${_module_target}")
        message(FATAL_ERROR
            "${_descriptor_rel}: module_target '${_module_target}' is not defined; define the IGameModule "
            "library before calling plana_add_game_project()")
    endif()
    if(NOT EXISTS "${CMAKE_SOURCE_DIR}/content/${_default_scene}")
        message(FATAL_ERROR "${_descriptor_rel}: default_scene 'content/${_default_scene}' does not exist")
    endif()

    set(PLANA_GP_DESCRIPTOR_REL "${_descriptor_rel}")
    set(PLANA_GP_MODULE_HEADER "${_module_header}")
    set(PLANA_GP_MODULE_CLASS "${_module_class}")
    set(PLANA_GP_DEFAULT_SCENE "${_default_scene}")
    set(_main "${CMAKE_CURRENT_BINARY_DIR}/generated/${_name}_GameMain.cpp")
    configure_file("${_PLANA_GAME_MAIN_TEMPLATE}" "${_main}" @ONLY)

    add_executable(${_executable} "${_main}")
    target_link_libraries(${_executable}
        PRIVATE
            plana::compiler_options
            ${_module_target}
            plana::cli_lib
    )

    set_property(GLOBAL APPEND PROPERTY PLANA_GAME_PROJECTS "${_name}")
    foreach(_key IN ITEMS display_name description kind executable game_module module_target default_scene)
        set_property(GLOBAL PROPERTY PLANA_GAME_PROJECT_${_name}_${_key} "${_${_key}}")
    endforeach()
    set_property(GLOBAL PROPERTY PLANA_GAME_PROJECT_${_name}_descriptor "${_descriptor_rel}")
endfunction()

# Writes <bin>/projects.json: the registry of game executables built by this preset.
function(plana_write_game_project_registry)
    get_property(_projects GLOBAL PROPERTY PLANA_GAME_PROJECTS)
    set(_registry "{}")
    string(JSON _registry SET "${_registry}" schema_version "${PLANA_GAME_PROJECT_SCHEMA_VERSION}")
    string(JSON _registry SET "${_registry}" projects "[]")
    set(_index 0)
    foreach(_name IN LISTS _projects)
        set(_entry "{}")
        _plana_json_quote(_quoted "${_name}")
        string(JSON _entry SET "${_entry}" name "${_quoted}")
        foreach(_key IN ITEMS display_name description kind game_module default_scene descriptor)
            get_property(_value GLOBAL PROPERTY PLANA_GAME_PROJECT_${_name}_${_key})
            _plana_json_quote(_quoted "${_value}")
            string(JSON _entry SET "${_entry}" ${_key} "${_quoted}")
        endforeach()
        get_property(_executable GLOBAL PROPERTY PLANA_GAME_PROJECT_${_name}_executable)
        string(JSON _entry SET "${_entry}" executable "\"$<TARGET_FILE_NAME:${_executable}>\"")
        string(JSON _registry SET "${_registry}" projects ${_index} "${_entry}")
        math(EXPR _index "${_index} + 1")
    endforeach()
    file(GENERATE OUTPUT "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/projects.json" CONTENT "${_registry}\n")
endfunction()
