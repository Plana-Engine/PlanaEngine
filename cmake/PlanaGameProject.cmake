# Content-layer game projects (games/*): milestone demos and real titles alike.
#
# Every project directory holds a `plana_project.json` descriptor, the single source of truth for:
#   - the executable CMake builds for it (main() is generated from cmake/templates/GameMain.cpp.in),
#   - the content-layer module DAG check (cmake/VerifyModuleDag.cmake),
#   - the build registry `<bin>/projects.json` read by scripts/dev/launcher.ps1 and AI agents.
#
# A project's CMakeLists.txt defines its IGameModule STATIC library and then calls
# `plana_add_game_project()`; the top-level CMakeLists.txt discovers project directories with
# `plana_add_game_projects()`, so adding a game never requires editing engine or launcher files.

set(PLANA_GAME_PROJECT_SCHEMA_VERSION 1)

set(PLANA_GAME_PROJECT_ENTRIES plana_project.json CMakeLists.txt README.md include src content)
set(PLANA_GAME_CONTENT_FOLDERS animation_graphs audio behaviors fonts localization materials models motions music particles playtests prefabs scenes sequences shaders tuning ui videos water local cooked)
set(_PLANA_GAME_MAIN_TEMPLATE "${CMAKE_CURRENT_LIST_DIR}/templates/GameMain.cpp.in")
set(_PLANA_GAME_LIBRARY_TEMPLATE "${CMAKE_CURRENT_LIST_DIR}/templates/GameLibraryMain.cpp.in")
set(_PLANA_ENGINE_EXPORTS_SCRIPT "${CMAKE_CURRENT_LIST_DIR}/WriteEngineExports.cmake")

function(_plana_game_project_get OUT_VAR JSON_TEXT DESCRIPTOR KEY)
    string(JSON _value ERROR_VARIABLE _err GET "${JSON_TEXT}" "${KEY}")
    if(_err OR "${_value}" STREQUAL "")
        message(FATAL_ERROR "${DESCRIPTOR}: missing or empty required key '${KEY}'")
    endif()
    set(${OUT_VAR} "${_value}" PARENT_SCOPE)
endfunction()

function(_plana_game_project_get_integer OUT_VAR JSON_TEXT DESCRIPTOR KEY MIN MAX)
    _plana_game_project_get(_value "${JSON_TEXT}" "${DESCRIPTOR}" ${KEY})
    if(NOT _value MATCHES "^[0-9]+$" OR _value LESS MIN OR _value GREATER MAX)
        message(FATAL_ERROR "${DESCRIPTOR}: '${KEY}' must be a whole number from ${MIN} to ${MAX}, got '${_value}'")
    endif()
    set(${OUT_VAR} "${_value}" PARENT_SCOPE)
endfunction()

function(_plana_game_project_get_languages OUT_LIST OUT_DEFAULT JSON_TEXT DESCRIPTOR)
    string(JSON _type ERROR_VARIABLE _err TYPE "${JSON_TEXT}" languages)
    if(_err OR NOT _type STREQUAL "ARRAY")
        message(FATAL_ERROR "${DESCRIPTOR}: missing required key 'languages' (the language codes the game ships, [\"ko\"])")
    endif()
    string(JSON _count LENGTH "${JSON_TEXT}" languages)
    if(_count EQUAL 0)
        message(FATAL_ERROR "${DESCRIPTOR}: 'languages' names no language")
    endif()
    set(_codes "")
    set(_initializer "")
    math(EXPR _last "${_count} - 1")
    foreach(_index RANGE ${_last})
        string(JSON _code GET "${JSON_TEXT}" languages ${_index})
        if(NOT _code MATCHES "^[a-z][a-z][a-z]?(-[A-Za-z0-9]+)*$")
            message(FATAL_ERROR "${DESCRIPTOR}: 'languages' holds '${_code}', which is not a language code such as ko or pt-BR")
        endif()
        if(_code IN_LIST _codes)
            message(FATAL_ERROR "${DESCRIPTOR}: 'languages' names '${_code}' twice")
        endif()
        list(APPEND _codes "${_code}")
        if(_initializer STREQUAL "")
            set(_initializer "\"${_code}\"")
        else()
            string(APPEND _initializer ", \"${_code}\"")
        endif()
    endforeach()
    _plana_game_project_get(_default "${JSON_TEXT}" "${DESCRIPTOR}" default_language)
    if(NOT _default IN_LIST _codes)
        message(FATAL_ERROR "${DESCRIPTOR}: default_language '${_default}' is not in 'languages' (${_codes})")
    endif()
    set(${OUT_LIST} "${_initializer}" PARENT_SCOPE)
    set(${OUT_DEFAULT} "${_default}" PARENT_SCOPE)
endfunction()

# Encodes a CMake string as a JSON string literal (quotes included).
function(_plana_json_quote OUT_VAR VALUE)
    string(REPLACE "\\" "\\\\" _escaped "${VALUE}")
    string(REPLACE "\"" "\\\"" _escaped "${_escaped}")
    set(${OUT_VAR} "\"${_escaped}\"" PARENT_SCOPE)
endfunction()

# PLANA_GAME_MODULE_DLL: an executable that links plana_engine_exports holds and exports every engine module game code
# may use (plana::gameplay and its PUBLIC links).
function(_plana_add_engine_exports)
    get_target_property(_modules plana_gameplay INTERFACE_LINK_LIBRARIES)
    list(FILTER _modules INCLUDE REGEX "^plana::")
    set(_objects "$<TARGET_OBJECTS:plana_gameplay>")
    foreach(_module IN LISTS _modules)
        list(APPEND _objects "$<TARGET_OBJECTS:${_module}>")
    endforeach()
    add_library(plana_engine_exports INTERFACE)
    if(NOT WIN32)
        target_link_libraries(plana_engine_exports INTERFACE ${_objects})
        return()
    endif()
    set(_definition "${CMAKE_CURRENT_BINARY_DIR}/plana_engine_exports.def")
    set(_object_list "${CMAKE_CURRENT_BINARY_DIR}/plana_engine_exports.txt")
    file(GENERATE OUTPUT "${_object_list}" CONTENT "$<JOIN:${_objects},\n>\n")
    add_custom_command(
        OUTPUT "${_definition}"
        COMMAND "${CMAKE_COMMAND}"
            "-DPLANA_OBJECT_LIST=${_object_list}"
            "-DPLANA_OUTPUT_FILE=${_definition}"
            -P "${_PLANA_ENGINE_EXPORTS_SCRIPT}"
        DEPENDS ${_objects} "${_object_list}" "${_PLANA_ENGINE_EXPORTS_SCRIPT}"
        COMMENT "Listing the engine functions game DLLs may use"
        VERBATIM
    )
    add_custom_target(plana_engine_exports_definition DEPENDS "${_definition}")
    add_dependencies(plana_engine_exports plana_engine_exports_definition)
    target_link_options(plana_engine_exports INTERFACE "/DEF:${_definition}")
    set_target_properties(plana_engine_exports PROPERTIES INTERFACE_LINK_DEPENDS "${_definition}")
endfunction()

# Builds LIBRARY, the game module MODULE_TARGET as a DLL beside EXECUTABLE, which loads it (runtime::GameLibrary). A DLL
# takes the engine from the one executable it was linked against.
function(plana_add_game_library LIBRARY EXECUTABLE MODULE_TARGET MODULE_HEADER MODULE_CLASS)
    set(PLANA_GP_MODULE_HEADER "${MODULE_HEADER}")
    set(PLANA_GP_MODULE_CLASS "${MODULE_CLASS}")
    target_link_libraries(${EXECUTABLE} PRIVATE plana_engine_exports)
    set_target_properties(${EXECUTABLE} PROPERTIES ENABLE_EXPORTS ON)
    set(_source "${CMAKE_CURRENT_BINARY_DIR}/generated/${LIBRARY}.cpp")
    configure_file("${_PLANA_GAME_LIBRARY_TEMPLATE}" "${_source}" @ONLY)
    # Object files only, so the DLL compiles like the game and links no static library: that would be a second engine.
    add_library(${LIBRARY}_entry OBJECT "${_source}")
    target_link_libraries(${LIBRARY}_entry PRIVATE plana::compiler_options ${MODULE_TARGET})
    set_target_properties(${LIBRARY}_entry PROPERTIES POSITION_INDEPENDENT_CODE ON)
    add_library(${LIBRARY} MODULE "$<TARGET_OBJECTS:${LIBRARY}_entry>" "$<TARGET_OBJECTS:${MODULE_TARGET}>")
    target_link_libraries(${LIBRARY} PRIVATE ${EXECUTABLE})
    set_target_properties(${LIBRARY} PROPERTIES
        PREFIX ""
        LINKER_LANGUAGE CXX
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
    if(MSVC)
        # Debuggers and crash reports then read the PDB copied beside the DLL's copy, not the one the next build writes.
        target_link_options(${LIBRARY} PRIVATE "/PDBALTPATH:%_PDB%")
    endif()
endfunction()

function(plana_add_game_projects)
    if(PLANA_GAME_MODULE_DLL)
        _plana_add_engine_exports()
    endif()
    file(GLOB _descriptors CONFIGURE_DEPENDS
        "${CMAKE_SOURCE_DIR}/games/*/plana_project.json"
    )
    list(SORT _descriptors)
    foreach(_descriptor IN LISTS _descriptors)
        get_filename_component(_project_dir "${_descriptor}" DIRECTORY)
        add_subdirectory("${_project_dir}")
    endforeach()
endfunction()

# A game target builds all its package and its runs need: its content beside the executable as it is now, and the cooked
# engine assets.
function(_plana_stage_game_content NAME EXECUTABLE CONTENT_DIR)
    foreach(_engine_target IN ITEMS plana_stage_engine_content plana_cook_default_assets)
        if(TARGET ${_engine_target})
            add_dependencies(${EXECUTABLE} ${_engine_target})
        endif()
    endforeach()
    if(NOT CONTENT_DIR)
        return()
    endif()
    add_custom_target(plana_stage_${NAME}_content
        COMMAND "${CMAKE_COMMAND}"
            "-DPLANA_SOURCE=${CONTENT_DIR}"
            "-DPLANA_DESTINATION=${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/games/${NAME}/content"
            "-DPLANA_COOKED_EXTENSIONS=gltf,glb,vrm,fbx,bin,png,jpg,jpeg,tga,material.json,water.json,shore.json,terrain.json,wav,mp3,flac,mp4,mov,webm,mkv"
            -P "${CMAKE_SOURCE_DIR}/cmake/MirrorContent.cmake"
        COMMENT "Staging the content of game project '${NAME}'"
        VERBATIM
    )
    add_dependencies(${EXECUTABLE} plana_stage_${NAME}_content)
    # Shipping builds cook elsewhere; plana_cooker --package checks the names there.
    if(TARGET plana_cook_default_assets AND NOT PLANA_SHIPPING)
        add_custom_target(plana_check_${NAME}_names
            COMMAND $<TARGET_FILE:plana_cooker>
                --check-game "${CMAKE_CURRENT_SOURCE_DIR}"
                --input "${CMAKE_SOURCE_DIR}/content"
            COMMENT "Checking the engine assets that game project '${NAME}' names"
            VERBATIM
        )
        add_dependencies(plana_check_${NAME}_names plana_cooker plana_cook_default_assets)
        add_dependencies(${EXECUTABLE} plana_check_${NAME}_names)
    endif()
endfunction()

function(_plana_check_game_project_layout PROJECT_DIR DESCRIPTOR_REL)
    set(_errors "")
    string(JOIN ", " _allowed_entries ${PLANA_GAME_PROJECT_ENTRIES})
    string(JOIN ", " _allowed_folders ${PLANA_GAME_CONTENT_FOLDERS})
    file(GLOB _entries RELATIVE "${PROJECT_DIR}" "${PROJECT_DIR}/*")
    list(FILTER _entries EXCLUDE REGEX "^\\.")  # editor/OS dotfiles
    foreach(_entry IN LISTS _entries)
        if(NOT _entry IN_LIST PLANA_GAME_PROJECT_ENTRIES)
            list(APPEND _errors "  - ${_entry} (allowed: ${_allowed_entries})")
        endif()
    endforeach()
    if(EXISTS "${PROJECT_DIR}/content")
        file(GLOB _content_entries RELATIVE "${PROJECT_DIR}/content" "${PROJECT_DIR}/content/*")
        list(FILTER _content_entries EXCLUDE REGEX "^\\.")
        foreach(_entry IN LISTS _content_entries)
            if(NOT IS_DIRECTORY "${PROJECT_DIR}/content/${_entry}" OR NOT _entry IN_LIST PLANA_GAME_CONTENT_FOLDERS)
                list(APPEND _errors "  - content/${_entry} (allowed folders: ${_allowed_folders})")
            endif()
        endforeach()
    endif()
    if(_errors)
        string(JOIN "\n" _error_text ${_errors})
        message(FATAL_ERROR
            "${DESCRIPTOR_REL}: game project folder does not follow the standard layout "
            "(AGENTS.md rule `game-projects`, PLANA_GAME_PROJECT_ENTRIES / PLANA_GAME_CONTENT_FOLDERS in "
            "cmake/PlanaGameProject.cmake):\n${_error_text}")
    endif()
endfunction()

function(_plana_prefab_functions OUT_VAR CONTENT_DIR ROOT_PREFIX DESCRIPTOR_REL)
    file(GLOB_RECURSE _prefabs CONFIGURE_DEPENDS RELATIVE "${CONTENT_DIR}/prefabs" "${CONTENT_DIR}/prefabs/*.prefab.json")
    list(SORT _prefabs)
    set(_text "")
    foreach(_rel IN LISTS _prefabs)
        if(NOT _rel MATCHES "^(([a-z0-9_]+/)*)([a-z0-9_]+)\\.prefab\\.json$")
            message(FATAL_ERROR
                "${DESCRIPTOR_REL}: prefab '${ROOT_PREFIX}prefabs/${_rel}' needs a snake_case file and folder name "
                "(it becomes a C++ name in Prefabs.h)")
        endif()
        set(_folders "${CMAKE_MATCH_1}")
        string(REPLACE "_" ";" _parts "${CMAKE_MATCH_3}")
        set(_function "")
        foreach(_part IN LISTS _parts)
            string(SUBSTRING "${_part}" 0 1 _first)
            string(TOUPPER "${_first}" _first_upper)
            string(SUBSTRING "${_part}" 1 -1 _rest)
            string(APPEND _function "${_first_upper}${_rest}")
        endforeach()
        if(_function MATCHES "^[0-9]")
            message(FATAL_ERROR "${DESCRIPTOR_REL}: prefab '${ROOT_PREFIX}prefabs/${_rel}' must not start with a digit")
        endif()
        set(_open "")
        set(_close "")
        if(NOT _folders STREQUAL "")
            string(REGEX REPLACE "/$" "" _folders "${_folders}")
            string(REPLACE "/" "::" _namespace "${_folders}")
            set(_open "namespace ${_namespace} {\n")
            set(_close "}  // namespace ${_namespace}\n")
        endif()
        string(APPEND _text
            "${_open}// ${ROOT_PREFIX}prefabs/${_rel}\n"
            "[[nodiscard]] inline core::PrefabPath ${_function}() {\n"
            "    return core::PrefabPath(\"${ROOT_PREFIX}prefabs/${_rel}\");\n"
            "}\n${_close}")
    endforeach()
    set(${OUT_VAR} "${_text}" PARENT_SCOPE)
endfunction()

function(_plana_generate_prefab_names NAME MODULE_TARGET DESCRIPTOR_REL)
    _plana_prefab_functions(_game "${CMAKE_CURRENT_SOURCE_DIR}/content" "game://" "${DESCRIPTOR_REL}")
    _plana_prefab_functions(_engine "${CMAKE_SOURCE_DIR}/content" "engine://" "${DESCRIPTOR_REL}")
    set(_include_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/include")
    set(_header "${_include_dir}/plana/games/${NAME}/Prefabs.h")
    string(CONCAT _text
        "#pragma once\n\n"
        "// Generated by cmake/PlanaGameProject.cmake from the prefabs/ folders; add, rename or delete a .prefab.json "
        "instead of editing this file.\n\n"
        "#include \"plana/world/Prefab.h\"\n\n"
        "namespace plana::games::${NAME}::prefabs {\n\n"
        "${_game}\n"
        "namespace engine {\n${_engine}}  // namespace engine\n\n"
        "}  // namespace plana::games::${NAME}::prefabs\n")
    set(_old "")
    if(EXISTS "${_header}")
        file(READ "${_header}" _old)
    endif()
    if(NOT _old STREQUAL _text)
        file(WRITE "${_header}" "${_text}")
    endif()
    target_include_directories(${MODULE_TARGET} PUBLIC "${_include_dir}")
endfunction()

# Cooks a game's images (.png/.jpg/.jpeg/.tga/.hdr), light profiles (.ies), models (.gltf/.glb/.vrm/.fbx), material
# instances (.material.json), terrains (.terrain.json), rivers (.water.json), sea shores (.shore.json), sounds
# (.wav/.mp3/.flac, to Opus .paudio) and videos (.mp4/.mov/.webm/.mkv; cooking them needs ffmpeg on PATH) under content/
# (minus local/ and cooked/). The key is the file's own path, game://<path in content/>.
function(_plana_cook_game_content NAME MODULE_TARGET CONTENT_DIR)
    file(GLOB_RECURSE _sources_rel CONFIGURE_DEPENDS RELATIVE "${CONTENT_DIR}"
        "${CONTENT_DIR}/*.png"
        "${CONTENT_DIR}/*.jpg"
        "${CONTENT_DIR}/*.jpeg"
        "${CONTENT_DIR}/*.tga"
        "${CONTENT_DIR}/*.hdr"
        "${CONTENT_DIR}/*.ies"
        "${CONTENT_DIR}/*.gltf"
        "${CONTENT_DIR}/*.glb"
        "${CONTENT_DIR}/*.vrm"
        "${CONTENT_DIR}/*.fbx"
        "${CONTENT_DIR}/*.material.json"
        "${CONTENT_DIR}/*.terrain.json"
        "${CONTENT_DIR}/*.wav"
        "${CONTENT_DIR}/*.mp3"
        "${CONTENT_DIR}/*.flac"
        "${CONTENT_DIR}/*.mp4"
        "${CONTENT_DIR}/*.mov"
        "${CONTENT_DIR}/*.webm"
        "${CONTENT_DIR}/*.mkv")
    list(FILTER _sources_rel EXCLUDE REGEX "^(local|cooked)/")
    # These hold numbers for a .terrain.json, not colors.
    list(FILTER _sources_rel EXCLUDE REGEX "\\.terrain\\.(heights|layers)\\.png$")
    if(NOT _sources_rel OR NOT TARGET plana_cooker)
        return()
    endif()
    list(SORT _sources_rel)
    file(GLOB_RECURSE _waters_rel CONFIGURE_DEPENDS RELATIVE "${CONTENT_DIR}"
        "${CONTENT_DIR}/*.water.json"
        "${CONTENT_DIR}/*.shore.json")
    list(FILTER _waters_rel EXCLUDE REGEX "^(local|cooked)/")
    # plana_cook_asset looks whether a source has a <file>.cook.json, so a new one must configure again.
    file(GLOB_RECURSE _sidecars CONFIGURE_DEPENDS "${CONTENT_DIR}/*.cook.json")
    # Without ffmpeg the video cook fails deep in the build; say so here, before anything builds.
    set(_videos_rel "${_sources_rel}")
    list(FILTER _videos_rel INCLUDE REGEX "\\.(mp4|mov|webm|mkv)$")
    if(_videos_rel)
        find_program(PLANA_FFMPEG ffmpeg)
        if(NOT PLANA_FFMPEG)
            message(FATAL_ERROR
                "Game project '${NAME}' has videos to cook and ffmpeg is not on PATH. "
                "Install it (Windows: winget install ffmpeg; Ubuntu: apt install ffmpeg), then configure again.")
        endif()
    endif()
    if(PLANA_SHIPPING)
        set(_cooked_dir "${CMAKE_CURRENT_BINARY_DIR}/cooked")
        set(_stamp_dir "${CMAKE_CURRENT_BINARY_DIR}/cooked_stamps")
    else()
        set(_cooked_dir "${CONTENT_DIR}/cooked")
        set(_stamp_dir "${_cooked_dir}/stamps")
    endif()
    set(_stamps "")
    foreach(_rel IN LISTS _sources_rel)
        set(_reads "")
        # An .fbx finds its images by name in its folder and below, so a new image there may be one of them.
        if(_rel MATCHES "\\.fbx$")
            get_filename_component(_folder "${CONTENT_DIR}/${_rel}" DIRECTORY)
            file(GLOB_RECURSE _reads CONFIGURE_DEPENDS
                "${_folder}/*.png" "${_folder}/*.jpg" "${_folder}/*.jpeg" "${_folder}/*.tga")
        elseif(_rel MATCHES "\\.terrain\\.json$")
            # The layers may be drawn after the first cook.
            string(REGEX REPLACE "json$" "layers.png" _layers_rel "${_rel}")
            file(GLOB _reads CONFIGURE_DEPENDS "${CONTENT_DIR}/${_layers_rel}")
        endif()
        plana_cook_asset(_stamps
            SOURCE "${CONTENT_DIR}/${_rel}"
            KEY "game://${_rel}"
            COOKED_DIR "${_cooked_dir}"
            STAMP_DIR "${_stamp_dir}"
            DEPENDS ${_reads}
        )
    endforeach()
    # Rivers and shores are baked over a cooked model, and only their files say which.
    set(_before_waters ${_stamps})
    foreach(_rel IN LISTS _waters_rel)
        plana_cook_asset(_stamps
            SOURCE "${CONTENT_DIR}/${_rel}"
            KEY "game://${_rel}"
            COOKED_DIR "${_cooked_dir}"
            STAMP_DIR "${_stamp_dir}"
            DEPENDS ${_before_waters}
        )
    endforeach()
    # A stamp without a source is from a removed or renamed one. Its assets are still in the manifest, which does not say
    # what they were cooked from, so cook everything into a new one.
    file(GLOB _old_stamps "${_stamp_dir}/*.stamp")
    list(REMOVE_ITEM _old_stamps ${_stamps})
    if(_old_stamps)
        file(REMOVE_RECURSE "${_stamp_dir}")
        file(REMOVE "${_cooked_dir}/asset_manifest.json")
    endif()
    set(_staged_cooked_dir "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/games/${NAME}/content/cooked")
    if(PLANA_SHIPPING)
        # plana_cooker --package reads <bin>/games/<name>/content/cooked.
        set(_staged_stamp "${CMAKE_CURRENT_BINARY_DIR}/cooked_staged.stamp")
        add_custom_command(
            OUTPUT "${_staged_stamp}"
            COMMAND "${CMAKE_COMMAND}" -E copy_directory "${_cooked_dir}" "${_staged_cooked_dir}"
            COMMAND "${CMAKE_COMMAND}" -E touch "${_staged_stamp}"
            DEPENDS ${_stamps}
            COMMENT "Staging the cooked images, models, sounds and videos of game project '${NAME}'"
            VERBATIM
        )
        list(APPEND _stamps "${_staged_stamp}")
    else()
        # Development runs read the checkout's; a copy here would only stand in for assets deleted there.
        file(REMOVE_RECURSE "${_staged_cooked_dir}")
    endif()
    add_custom_target(plana_cook_${NAME}_content DEPENDS ${_stamps})
    add_dependencies(plana_cook_${NAME}_content plana_cooker_stamp)
    add_dependencies(${MODULE_TARGET} plana_cook_${NAME}_content)
endfunction()

function(plana_add_game_project)
    set(_descriptor "${CMAKE_CURRENT_SOURCE_DIR}/plana_project.json")
    if(NOT EXISTS "${_descriptor}")
        message(FATAL_ERROR "plana_add_game_project(): '${_descriptor}' not found")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_descriptor}")
    file(RELATIVE_PATH _descriptor_rel "${CMAKE_SOURCE_DIR}" "${_descriptor}")
    _plana_check_game_project_layout("${CMAKE_CURRENT_SOURCE_DIR}" "${_descriptor_rel}")
    file(READ "${_descriptor}" _json)

    _plana_game_project_get(_schema "${_json}" "${_descriptor_rel}" schema_version)
    if(NOT _schema EQUAL PLANA_GAME_PROJECT_SCHEMA_VERSION)
        message(FATAL_ERROR
            "${_descriptor_rel}: unsupported schema_version ${_schema} "
            "(expected ${PLANA_GAME_PROJECT_SCHEMA_VERSION})")
    endif()
    set(_keys name display_name executable module_target module_header module_class default_scene)
    foreach(_key IN LISTS _keys)
        _plana_game_project_get(_${_key} "${_json}" "${_descriptor_rel}" ${_key})
    endforeach()
    _plana_game_project_get_integer(_fixed_tick_hz "${_json}" "${_descriptor_rel}" fixed_tick_hz 10 240)
    _plana_game_project_get(_gravity_mps2 "${_json}" "${_descriptor_rel}" gravity_mps2)
    if(NOT _gravity_mps2 MATCHES "^[0-9]+(\\.[0-9]+)?$")
        message(FATAL_ERROR
            "${_descriptor_rel}: 'gravity_mps2' must be a number of m/s^2 pulling down (9.81 on Earth), got "
            "'${_gravity_mps2}'")
    endif()
    _plana_game_project_get_integer(_max_physics_bodies "${_json}" "${_descriptor_rel}" max_physics_bodies 1 1048576)
    _plana_game_project_get_integer(_max_contacts "${_json}" "${_descriptor_rel}" max_contacts 1 1048576)
    _plana_game_project_get_integer(
        _ui_reference_width_pixels "${_json}" "${_descriptor_rel}" ui_reference_width_pixels 1 16384)
    _plana_game_project_get_integer(
        _ui_reference_height_pixels "${_json}" "${_descriptor_rel}" ui_reference_height_pixels 1 16384)
    _plana_game_project_get_languages(_languages _default_language "${_json}" "${_descriptor_rel}")
    string(JSON _description ERROR_VARIABLE _desc_err GET "${_json}" description)
    if(_desc_err)
        set(_description "")
    endif()

    get_filename_component(_dir_name "${CMAKE_CURRENT_SOURCE_DIR}" NAME)
    if(NOT _name STREQUAL _dir_name)
        message(FATAL_ERROR "${_descriptor_rel}: 'name' (${_name}) must match its directory name (${_dir_name})")
    endif()
    if(NOT TARGET "${_module_target}")
        message(FATAL_ERROR
            "${_descriptor_rel}: module_target '${_module_target}' is not defined; define the IGameModule "
            "library before calling plana_add_game_project()")
    endif()
    plana_precompile_world_header(${_module_target})
    if(_default_scene MATCHES "^engine://(.+)$")
        set(_default_scene_file "${CMAKE_SOURCE_DIR}/content/${CMAKE_MATCH_1}")
    elseif(_default_scene MATCHES "^game://(.+)$")
        set(_default_scene_file "${CMAKE_CURRENT_SOURCE_DIR}/content/${CMAKE_MATCH_1}")
    else()
        message(FATAL_ERROR
            "${_descriptor_rel}: default_scene '${_default_scene}' must start with engine:// or game://")
    endif()
    if(NOT EXISTS "${_default_scene_file}")
        message(FATAL_ERROR "${_descriptor_rel}: default_scene '${_default_scene}' does not exist (${_default_scene_file})")
    endif()

    _plana_generate_prefab_names("${_name}" "${_module_target}" "${_descriptor_rel}")

    set(PLANA_GP_NAME "${_name}")
    set(PLANA_GP_DESCRIPTOR_REL "${_descriptor_rel}")
    set(PLANA_GP_MODULE_HEADER "${_module_header}")
    set(PLANA_GP_MODULE_CLASS "${_module_class}")
    set(PLANA_GP_DEFAULT_SCENE "${_default_scene}")
    set(PLANA_GP_FIXED_TICK_HZ "${_fixed_tick_hz}")
    set(PLANA_GP_GRAVITY_MPS2 "${_gravity_mps2}")
    set(PLANA_GP_MAX_PHYSICS_BODIES "${_max_physics_bodies}")
    set(PLANA_GP_MAX_CONTACTS "${_max_contacts}")
    set(PLANA_GP_UI_REFERENCE_WIDTH_PIXELS "${_ui_reference_width_pixels}")
    set(PLANA_GP_UI_REFERENCE_HEIGHT_PIXELS "${_ui_reference_height_pixels}")
    set(PLANA_GP_LANGUAGES "${_languages}")
    set(PLANA_GP_DEFAULT_LANGUAGE "${_default_language}")
    set(_main "${CMAKE_CURRENT_BINARY_DIR}/generated/${_name}_GameMain.cpp")
    configure_file("${_PLANA_GAME_MAIN_TEMPLATE}" "${_main}" @ONLY)

    if(PLANA_GAME_MODULE_DLL)
        # The DLL links the executable, so a target with the game's name builds both.
        set(_game_library "${_executable}_game")
        add_custom_target(${_executable} DEPENDS ${_game_library})
        set(_executable "${_executable}_host")
        set(_game_links "")
    else()
        set(_game_links ${_module_target})
    endif()
    add_executable(${_executable} "${_main}")
    plana_add_windows_exe_resources(${_executable})
    if(PLANA_SHIPPING)
        set(_entry_library plana::launch)
        target_compile_definitions(${_executable} PRIVATE PLANA_SHIPPING=1)
    else()
        set(_entry_library plana::cli_lib)
    endif()
    target_link_libraries(${_executable}
        PRIVATE
            plana::compiler_options
            ${_game_links}
            ${_entry_library}
    )
    if(PLANA_GAME_MODULE_DLL)
        string(REGEX REPLACE "_host$" "" _output_name "${_executable}")
        set_target_properties(${_executable} PROPERTIES OUTPUT_NAME "${_output_name}")
        target_compile_definitions(${_executable} PRIVATE PLANA_GAME_LIBRARY="$<TARGET_FILE_NAME:${_game_library}>")
        if(NOT WIN32)
            set_target_properties(${_module_target} PROPERTIES POSITION_INDEPENDENT_CODE ON)
            # A library with GNU unique symbols is never unloaded.
            target_compile_options(${_module_target} PRIVATE $<$<CXX_COMPILER_ID:GNU>:-fno-gnu-unique>)
        endif()
        plana_add_game_library(
            ${_game_library} ${_executable} ${_module_target} "${_module_header}" "${_module_class}")
        plana_record_build(${_executable} ${_game_library})
    else()
        plana_record_build(${_executable} ${_executable})
    endif()
    plana_link_while_running(${_executable})

    set(_content_dir "")
    if(IS_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/content")
        set(_content_dir "${CMAKE_CURRENT_SOURCE_DIR}/content")
        _plana_cook_game_content("${_name}" "${_module_target}" "${_content_dir}")
    endif()
    _plana_stage_game_content("${_name}" "${_executable}" "${_content_dir}")

    set_property(GLOBAL APPEND PROPERTY PLANA_GAME_PROJECTS "${_name}")
    foreach(_key IN ITEMS display_name description executable module_target module_header module_class default_scene content_dir)
        set_property(GLOBAL PROPERTY PLANA_GAME_PROJECT_${_name}_${_key} "${_${_key}}")
    endforeach()
    set_property(GLOBAL PROPERTY PLANA_GAME_PROJECT_${_name}_descriptor "${_descriptor_rel}")
endfunction()

# Links the module libraries of the games named after TARGET and generates plana/games/AllGameModules.h of them, so tests
# (e.g. the static content audit) reach every linked game without a hand-kept list.
function(plana_link_game_modules TARGET)
    set(_projects ${ARGN})
    list(LENGTH _projects _count)
    set(_module_targets "")
    set(_includes "")
    set(_entries "")
    foreach(_name IN LISTS _projects)
        get_property(_module_target GLOBAL PROPERTY PLANA_GAME_PROJECT_${_name}_module_target)
        get_property(_module_header GLOBAL PROPERTY PLANA_GAME_PROJECT_${_name}_module_header)
        get_property(_module_class GLOBAL PROPERTY PLANA_GAME_PROJECT_${_name}_module_class)
        list(APPEND _module_targets "${_module_target}")
        string(APPEND _includes "#include \"${_module_header}\"\n")
        string(APPEND _entries "    Modules.push_back(std::make_unique<${_module_class}>());\n")
    endforeach()

    set(_include_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/${TARGET}/include")
    set(_header "${_include_dir}/plana/games/AllGameModules.h")
    string(CONCAT _text
        "#pragma once\n\n"
        "// Generated by cmake/PlanaGameProject.cmake from games/*/plana_project.json -- do not edit.\n\n"
        "#include <memory>\n"
        "#include <vector>\n\n"
        "#include \"plana/gameplay/GameModule.h\"\n"
        "${_includes}\n"
        "namespace plana::games {\n\n"
        "[[nodiscard]] inline std::vector<std::unique_ptr<gameplay::IGameModule>> CreateAllGameModules() {\n"
        "    std::vector<std::unique_ptr<gameplay::IGameModule>> Modules;\n"
        "    Modules.reserve(${_count}u);\n"
        "${_entries}"
        "    return Modules;\n"
        "}\n\n"
        "}  // namespace plana::games\n")
    set(_old "")
    if(EXISTS "${_header}")
        file(READ "${_header}" _old)
    endif()
    if(NOT _old STREQUAL _text)
        file(WRITE "${_header}" "${_text}")
    endif()

    target_include_directories(${TARGET} PRIVATE "${_include_dir}")
    if(_module_targets)
        target_link_libraries(${TARGET} PUBLIC ${_module_targets})
    endif()
endfunction()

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
        foreach(_key IN ITEMS display_name description default_scene content_dir descriptor)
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
