# Enforces PlanaEngine's strict one-way module dependency DAG at CMake configure time.
# Matches docs/ARCHITECTURE.md §2 across both active (M0-M6) and scheduled (M8-M11) modules,
# plus content-layer targets (samples/*, later games/*) that must only reach the engine through
# runtime/gameplay/cli_lib.

function(_plana_assert_allowed_deps TARGET_NAME)
    if(NOT TARGET "${TARGET_NAME}")
        return()
    endif()

    set(_allowed "plana::compiler_options" ${ARGN})
    set(_raw_links "")

    get_target_property(_priv_links "${TARGET_NAME}" LINK_LIBRARIES)
    if(_priv_links)
        list(APPEND _raw_links ${_priv_links})
    endif()

    get_target_property(_pub_links "${TARGET_NAME}" INTERFACE_LINK_LIBRARIES)
    if(_pub_links)
        list(APPEND _raw_links ${_pub_links})
    endif()

    string(JOIN ";" _joined_links ${_raw_links})
    string(REGEX MATCHALL "plana(::|_)[A-Za-z0-9_]+" _plana_tokens "${_joined_links}")

    foreach(_tok IN LISTS _plana_tokens)
        if(_tok STREQUAL "plana_devtools_lib")
            set(_canonical "plana::devtools")
        else()
            string(REGEX REPLACE "^plana_" "plana::" _canonical "${_tok}")
        endif()

        if(NOT "${_canonical}" IN_LIST _allowed)
            string(JOIN ", " _allowed_str ${_allowed})
            message(FATAL_ERROR
                "Module DAG violation: target '${TARGET_NAME}' links forbidden engine module "
                "'${_canonical}'. Allowed engine dependencies: [${_allowed_str}]")
        endif()
    endforeach()
endfunction()

_plana_assert_allowed_deps(plana_core)
_plana_assert_allowed_deps(plana_platform   plana::core)
_plana_assert_allowed_deps(plana_asset      plana::core plana::platform)
_plana_assert_allowed_deps(plana_rhi        plana::core plana::platform)
_plana_assert_allowed_deps(plana_render     plana::core plana::asset plana::rhi)
_plana_assert_allowed_deps(plana_world      plana::core plana::platform)
_plana_assert_allowed_deps(plana_physics    plana::core plana::asset plana::world)
_plana_assert_allowed_deps(plana_anim       plana::core plana::asset plana::world)
_plana_assert_allowed_deps(plana_audio      plana::core plana::platform plana::asset)
_plana_assert_allowed_deps(plana_ui         plana::core plana::platform plana::asset)
_plana_assert_allowed_deps(plana_ai         plana::core plana::world plana::physics)
_plana_assert_allowed_deps(plana_net        plana::core plana::platform plana::world)
_plana_assert_allowed_deps(plana_gameplay   plana::core plana::platform plana::world plana::physics plana::ai)
_plana_assert_allowed_deps(plana_runtime
    plana::core plana::platform plana::asset plana::render plana::world
    plana::physics plana::anim plana::audio plana::ui plana::ai plana::net plana::gameplay
)
_plana_assert_allowed_deps(plana_agent      plana::runtime)
_plana_assert_allowed_deps(plana_cooker_lib plana::core plana::platform plana::asset)
_plana_assert_allowed_deps(plana_devtools_lib plana::runtime plana::render plana::agent)
_plana_assert_allowed_deps(plana_cli_lib    plana::runtime plana::agent plana::devtools)

# Content layer (samples/*, games/*): game rules live here and reach the engine only through
# runtime + gameplay (+ cli_lib for the executable entry point). Every project registered by
# plana_add_game_project() (cmake/PlanaGameProject.cmake) is checked automatically: its IGameModule
# library may use runtime/gameplay/cli_lib, and its generated executable only that library + cli_lib.
get_property(_plana_game_projects GLOBAL PROPERTY PLANA_GAME_PROJECTS)
foreach(_plana_project IN LISTS _plana_game_projects)
    get_property(_plana_module GLOBAL PROPERTY PLANA_GAME_PROJECT_${_plana_project}_module_target)
    get_property(_plana_exe GLOBAL PROPERTY PLANA_GAME_PROJECT_${_plana_project}_executable)
    string(REGEX REPLACE "^plana_" "plana::" _plana_module_canonical "${_plana_module}")
    _plana_assert_allowed_deps(${_plana_module} plana::runtime plana::gameplay plana::cli_lib)
    _plana_assert_allowed_deps(${_plana_exe} ${_plana_module_canonical} plana::cli_lib)
endforeach()
unset(_plana_game_projects)
unset(_plana_project)
unset(_plana_module)
unset(_plana_exe)
unset(_plana_module_canonical)
