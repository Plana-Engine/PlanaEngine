# AGENTS.md rule `doc-paths-exist`: every repository path a Markdown document names (engine/..., tools/...,
# scripts/..., content/..., tests/..., cmake/..., docs/..., games/..., .github/...) must exist, so an agent that
# follows a document never lands on a renamed or deleted file. Paths with a placeholder (<name>, *, {a,b}) are
# checked up to the folder that holds the placeholder. Runs as CTest `plana_doc_paths_check`.
# Usage: cmake -DSOURCE_ROOT=<repo> -P cmake/CheckDocPaths.cmake
cmake_minimum_required(VERSION 3.25)

if(NOT DEFINED SOURCE_ROOT)
    message(FATAL_ERROR "SOURCE_ROOT must be provided to CheckDocPaths.cmake")
endif()

# Paths that may be missing from a fresh clone, each with its reason. Keep this list short.
set(ALLOWED_MISSING_PREFIXES
    "content/local"  # the user's own ignored assets and generated scenes
    "content/cooked"  # cooker output, created by the build
)
set(ALLOWED_MISSING_PATHS
    "engine/x"  # ARCHITECTURE.md example of a path without its engine:// prefix
    "tools/list"  # MCP method name, not a file
    "games/mini_city"  # planned Stage 3 game (ROADMAP)
    "games/first_person_sample"  # planned Stage 2 sample (ROADMAP)
    "games/third_person_sample"  # planned Stage 2 sample (ROADMAP)
    "content/ui"  # planned UI content folder (RUNTIME_UI_ARCHITECTURE_RESEARCH.md proposal)
)

file(GLOB ROOT_DOCS LIST_DIRECTORIES false "${SOURCE_ROOT}/*.md")
file(GLOB_RECURSE NESTED_DOCS LIST_DIRECTORIES false "${SOURCE_ROOT}/docs/*.md" "${SOURCE_ROOT}/games/*.md")

set(PATH_REGEX "(^|[^A-Za-z0-9_./-])((engine|tools|scripts|content|tests|cmake|docs|games|\\.github)/[A-Za-z0-9_./-]*[A-Za-z0-9_])([*<{]?)")
set(DEAD_PATHS "")
foreach(DOC_PATH IN LISTS ROOT_DOCS NESTED_DOCS)
    file(RELATIVE_PATH DOC_NAME "${SOURCE_ROOT}" "${DOC_PATH}")
    file(STRINGS "${DOC_PATH}" DOC_LINES REGEX "(engine|tools|scripts|content|tests|cmake|docs|games|\\.github)/")
    foreach(DOC_LINE IN LISTS DOC_LINES)
        string(REGEX MATCHALL "${PATH_REGEX}" LINE_MATCHES "${DOC_LINE}")
        foreach(LINE_MATCH IN LISTS LINE_MATCHES)
            string(REGEX MATCH "${PATH_REGEX}" UNUSED "${LINE_MATCH}")
            set(NAMED_PATH "${CMAKE_MATCH_2}")
            if(CMAKE_MATCH_4)
                # A placeholder follows (cmake/Check*.cmake, scenes/<name>): check the folder before it.
                get_filename_component(NAMED_PATH "${NAMED_PATH}" DIRECTORY)
            endif()
            if(EXISTS "${SOURCE_ROOT}/${NAMED_PATH}")
                continue()
            endif()
            list(FIND ALLOWED_MISSING_PATHS "${NAMED_PATH}" ALLOWED_INDEX)
            if(NOT ALLOWED_INDEX EQUAL -1)
                continue()
            endif()
            set(IS_ALLOWED_PREFIX FALSE)
            foreach(ALLOWED_PREFIX IN LISTS ALLOWED_MISSING_PREFIXES)
                string(FIND "${NAMED_PATH}/" "${ALLOWED_PREFIX}/" PREFIX_AT)
                if(PREFIX_AT EQUAL 0)
                    set(IS_ALLOWED_PREFIX TRUE)
                endif()
            endforeach()
            if(NOT IS_ALLOWED_PREFIX)
                list(APPEND DEAD_PATHS "  - ${DOC_NAME}: ${NAMED_PATH}")
            endif()
        endforeach()
    endforeach()
endforeach()

if(DEAD_PATHS)
    list(REMOVE_DUPLICATES DEAD_PATHS)
    string(JOIN "\n" DEAD_PATH_TEXT ${DEAD_PATHS})
    message(FATAL_ERROR
        "Documents name repository paths that do not exist (AGENTS.md rule `doc-paths-exist`). Point them at the "
        "current file, or drop the path if the file is gone:\n${DEAD_PATH_TEXT}")
endif()
