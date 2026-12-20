# Fails when a committed data file references the gitignored local-only content tree (AGENTS.md rule
# `local-only-content`). Kept separate from scripts/check/check_style.py: it guards asset licenses, not code style, and runs even
# when PLANA_ENFORCE_STYLE is OFF. Usage: cmake -DSOURCE_ROOT=<repo> -P cmake/CheckLocalContentRefs.cmake
cmake_minimum_required(VERSION 3.25)

if(NOT DEFINED SOURCE_ROOT)
    message(FATAL_ERROR "SOURCE_ROOT must be provided to CheckLocalContentRefs.cmake")
endif()

# Committed data files (scenes, prefabs, config JSON, glTF, test fixtures) must never reference the gitignored
# `content/local/` tree (VFS `engine://local/...`, or a game's `game://local/...`), or the file only works on the
# machine that has the local assets. Code, scripts, and docs may name the folder (Editor/launcher list it, tools
# convert it), so only data files are scanned. The gitignored trees themselves are skipped.
# Paths are relative to SOURCE_ROOT, so the filters below never read the checkout's own path as a regex.
file(GLOB_RECURSE LOCAL_REF_DATA_FILES
    LIST_DIRECTORIES false
    RELATIVE "${SOURCE_ROOT}"
    "${SOURCE_ROOT}/content/*.json"
    "${SOURCE_ROOT}/content/*.gltf"
    "${SOURCE_ROOT}/games/*.json"
    "${SOURCE_ROOT}/games/*.gltf"
    "${SOURCE_ROOT}/tests/*.json"
)
list(FILTER LOCAL_REF_DATA_FILES EXCLUDE REGEX "^content/(local|cooked|external)/")
list(FILTER LOCAL_REF_DATA_FILES EXCLUDE REGEX "^games/[^/]+/content/(local|cooked)/")
set(LOCAL_REF_REGEX "(^|[\"/\\\\])local[/\\\\]")
set(LOCAL_REF_ERRORS "")
foreach(DATA_REL IN LISTS LOCAL_REF_DATA_FILES)
    file(STRINGS "${SOURCE_ROOT}/${DATA_REL}" LOCAL_REF_LINES REGEX "${LOCAL_REF_REGEX}")
    foreach(BAD_LINE IN LISTS LOCAL_REF_LINES)
        string(STRIP "${BAD_LINE}" BAD_LINE)
        list(APPEND LOCAL_REF_ERRORS "  - ${DATA_REL}: ${BAD_LINE}")
    endforeach()
endforeach()

if(LOCAL_REF_ERRORS)
    string(JOIN "\n" LOCAL_REF_TEXT ${LOCAL_REF_ERRORS})
    message(FATAL_ERROR
        "Committed data file(s) reference local-only content (AGENTS.md rule `local-only-content`):\n${LOCAL_REF_TEXT}")
endif()
