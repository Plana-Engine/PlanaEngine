# Content root rules (AGENTS.md rule `game-projects`) for committed data under the root content/,
# games/<name>/content/ and the test-only engine scenes in tests/scenes/.
# Usage: cmake -DSOURCE_ROOT=<repo> -P cmake/CheckContentPaths.cmake
#   1. No shadowing: a game content root never holds a file at the same relative path as the root content/
#      (each file has one owner; a game overrides engine data by pointing at its own game:// file instead).
#   2. Direction: engine content (root content/) never references game:// (it must work without any game).
#   3. Prefixes: content file paths in data carry engine:// or game:// ("scenes/x.scene.json" alone does not load).
#   4. Engine scenes never declare "required_game_module": a scene that needs a game's rules belongs in that
#      game's content/scenes/ (engine scenes may still hold engine components such as Ragdoll as props).
# Gitignored trees (local/, cooked/) and downloaded content/external/ are skipped.
cmake_minimum_required(VERSION 3.25)

if(NOT DEFINED SOURCE_ROOT)
    message(FATAL_ERROR "SOURCE_ROOT must be provided to CheckContentPaths.cmake")
endif()

set(CONTENT_PATH_ERRORS "")

# Relative paths of the committed files under one content root.
function(_plana_list_content_files ROOT OUT_VAR)
    file(GLOB_RECURSE ROOT_FILES LIST_DIRECTORIES false RELATIVE "${ROOT}" "${ROOT}/*")
    list(FILTER ROOT_FILES EXCLUDE REGEX "^(local|cooked|external)/")
    set(${OUT_VAR} "${ROOT_FILES}" PARENT_SCOPE)
endfunction()

_plana_list_content_files("${SOURCE_ROOT}/content" ENGINE_FILES)

# 1. Shadowing between the root content/ and each game's content/.
file(GLOB GAME_CONTENT_ROOTS LIST_DIRECTORIES true "${SOURCE_ROOT}/games/*/content")
foreach(GAME_ROOT IN LISTS GAME_CONTENT_ROOTS)
    if(NOT IS_DIRECTORY "${GAME_ROOT}")
        continue()
    endif()
    _plana_list_content_files("${GAME_ROOT}" GAME_FILES)
    foreach(REL IN LISTS GAME_FILES)
        if(REL IN_LIST ENGINE_FILES)
            file(RELATIVE_PATH GAME_REL "${SOURCE_ROOT}" "${GAME_ROOT}/${REL}")
            list(APPEND CONTENT_PATH_ERRORS
                "  - ${GAME_REL}: same path as content/${REL} (rename one, game content must not shadow engine content)")
        endif()
    endforeach()
endforeach()

# Data files scanned for rules 2 and 3.
# Paths are relative to SOURCE_ROOT, so the filters below never read the checkout's own path as a regex.
file(GLOB_RECURSE CONTENT_DATA_FILES
    LIST_DIRECTORIES false
    RELATIVE "${SOURCE_ROOT}"
    "${SOURCE_ROOT}/content/*.json"
    "${SOURCE_ROOT}/content/*.gltf"
    "${SOURCE_ROOT}/games/*/content/*.json"
    "${SOURCE_ROOT}/games/*/plana_project.json"
    "${SOURCE_ROOT}/tests/scenes/*.json"
)
list(FILTER CONTENT_DATA_FILES EXCLUDE REGEX "^content/(local|cooked|external)/")
list(FILTER CONTENT_DATA_FILES EXCLUDE REGEX "^games/[^/]+/content/(local|cooked)/")

# A quoted value that starts with a content folder name and ends in a file extension, with no root prefix.
# Cooked asset keys ("engine://models/pbr_test_kit/mesh_0") carry the prefix too; AssetManager refuses bare keys.
set(BARE_PATH_REGEX "\"(animation_graphs|config|models|motions|music|particles|prefabs|scenes|ui|local)/[^\"]*\\.[A-Za-z0-9]+\"")

foreach(DATA_REL IN LISTS CONTENT_DATA_FILES)
    set(DATA_PATH "${SOURCE_ROOT}/${DATA_REL}")
    if(DATA_REL MATCHES "^(content|tests/scenes)/")
        file(STRINGS "${DATA_PATH}" GAME_REF_LINES REGEX "game://")
        foreach(BAD_LINE IN LISTS GAME_REF_LINES)
            string(STRIP "${BAD_LINE}" BAD_LINE)
            list(APPEND CONTENT_PATH_ERRORS "  - ${DATA_REL}: engine content references game:// (${BAD_LINE})")
        endforeach()
        file(STRINGS "${DATA_PATH}" GAME_MODULE_LINES REGEX "\"required_game_module\"")
        foreach(BAD_LINE IN LISTS GAME_MODULE_LINES)
            string(STRIP "${BAD_LINE}" BAD_LINE)
            list(APPEND CONTENT_PATH_ERRORS
                "  - ${DATA_REL}: engine scene declares a game module, move it to games/<name>/content/scenes/ (${BAD_LINE})")
        endforeach()
    endif()
    file(STRINGS "${DATA_PATH}" BARE_LINES REGEX "${BARE_PATH_REGEX}")
    foreach(BAD_LINE IN LISTS BARE_LINES)
        string(STRIP "${BAD_LINE}" BAD_LINE)
        list(APPEND CONTENT_PATH_ERRORS
            "  - ${DATA_REL}: content path without engine:// or game:// prefix (${BAD_LINE})")
    endforeach()
endforeach()

if(CONTENT_PATH_ERRORS)
    string(JOIN "\n" CONTENT_PATH_TEXT ${CONTENT_PATH_ERRORS})
    message(FATAL_ERROR "Content root rule violations (AGENTS.md rule `game-projects`):\n${CONTENT_PATH_TEXT}")
endif()
