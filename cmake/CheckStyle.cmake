# Enforces PlanaEngine file naming (.h/.cpp PascalCase) and clang-format compliance.
cmake_minimum_required(VERSION 3.25)

if(NOT DEFINED SOURCE_ROOT)
    message(FATAL_ERROR "SOURCE_ROOT must be provided to CheckStyle.cmake")
endif()

file(GLOB_RECURSE ALL_CODE_FILES
    LIST_DIRECTORIES false
    "${SOURCE_ROOT}/engine/*.h"
    "${SOURCE_ROOT}/engine/*.hpp"
    "${SOURCE_ROOT}/engine/*.cpp"
    "${SOURCE_ROOT}/engine/*.cc"
    "${SOURCE_ROOT}/engine/*.cxx"
    "${SOURCE_ROOT}/tools/*.h"
    "${SOURCE_ROOT}/tools/*.hpp"
    "${SOURCE_ROOT}/tools/*.cpp"
    "${SOURCE_ROOT}/tools/*.cc"
    "${SOURCE_ROOT}/tools/*.cxx"
    "${SOURCE_ROOT}/samples/*.h"
    "${SOURCE_ROOT}/samples/*.hpp"
    "${SOURCE_ROOT}/samples/*.cpp"
    "${SOURCE_ROOT}/samples/*.cc"
    "${SOURCE_ROOT}/samples/*.cxx"
    "${SOURCE_ROOT}/tests/*.h"
    "${SOURCE_ROOT}/tests/*.hpp"
    "${SOURCE_ROOT}/tests/*.cpp"
    "${SOURCE_ROOT}/tests/*.cc"
    "${SOURCE_ROOT}/tests/*.cxx"
)

set(NAMING_ERRORS "")
foreach(FILE_PATH IN LISTS ALL_CODE_FILES)
    get_filename_component(FILE_NAME "${FILE_PATH}" NAME)
    if(NOT FILE_NAME MATCHES "^[A-Z][A-Za-z0-9]*\\.(h|cpp)$")
        list(APPEND NAMING_ERRORS
            "  - ${FILE_PATH} (must use PascalCase and .h/.cpp extension)")
    endif()
endforeach()

if(NAMING_ERRORS)
    string(JOIN "\n" ERROR_TEXT ${NAMING_ERRORS})
    message(FATAL_ERROR "File naming style violation(s) detected:\n${ERROR_TEXT}")
endif()

# Enforce AGENTS.md §3.2 Header Isolation: never leak OS/SDK/third-party headers in public headers.
file(GLOB_RECURSE PUBLIC_HEADERS
    LIST_DIRECTORIES false
    "${SOURCE_ROOT}/engine/*/include/*.h"
    "${SOURCE_ROOT}/engine/*/include/*.hpp"
    "${SOURCE_ROOT}/tools/*/include/*.h"
    "${SOURCE_ROOT}/tools/*/include/*.hpp"
)

set(HEADER_ISOLATION_ERRORS "")
set(PREFIX_ERRORS "")
set(FORBIDDEN_INCLUDE_REGEX
    "^[ \t]*#[ \t]*include[ \t]*[<\"](Windows\\.h|windows\\.h|WinSock2\\.h|winsock2\\.h|WS2tcpip\\.h|sys/socket\\.h|SDL3/|vulkan/|vk_mem_alloc\\.h|Volk/|volk\\.h|slang\\.h|slang-com-ptr\\.h|Jolt/|imgui\\.h|imgui_internal\\.h|imgui_impl_|fastgltf/|stb_image|lodepng\\.h|tracy/)([^>\"]*)[>\"]"
)
set(FORBIDDEN_PREFIX_REGEX
    "(^|[^A-Za-z0-9_])(class|struct|enum)[ \t]+(class[ \t]+)?(Plana|plana_)[A-Za-z0-9_]+"
)

foreach(HDR_PATH IN LISTS PUBLIC_HEADERS)
    file(STRINGS "${HDR_PATH}" VIOLATING_LINES REGEX "${FORBIDDEN_INCLUDE_REGEX}")
    foreach(BAD_LINE IN LISTS VIOLATING_LINES)
        list(APPEND HEADER_ISOLATION_ERRORS "  - ${HDR_PATH}: ${BAD_LINE}")
    endforeach()

    file(STRINGS "${HDR_PATH}" PREFIX_LINES REGEX "${FORBIDDEN_PREFIX_REGEX}")
    foreach(BAD_PREFIX IN LISTS PREFIX_LINES)
        list(APPEND PREFIX_ERRORS "  - ${HDR_PATH}: ${BAD_PREFIX}")
    endforeach()
endforeach()

if(HEADER_ISOLATION_ERRORS)
    string(JOIN "\n" ISOLATION_TEXT ${HEADER_ISOLATION_ERRORS})
    message(FATAL_ERROR
        "Public header isolation violation(s) detected (isolate OS/SDK headers in .cpp files):\n${ISOLATION_TEXT}")
endif()

if(PREFIX_ERRORS)
    string(JOIN "\n" PREFIX_TEXT ${PREFIX_ERRORS})
    message(FATAL_ERROR
        "Forbidden Plana*/plana_* type prefix detected (AGENTS.md §3.1 No-Prefix rule):\n${PREFIX_TEXT}")
endif()

if(DEFINED CLANG_FORMAT_EXE AND EXISTS "${CLANG_FORMAT_EXE}" AND ALL_CODE_FILES AND CLANG_FORMAT_REQUIRED_MAJOR)
    # Other clang-format majors format differently; skip (not fail) so version drift on a
    # machine/runner does not break the build. Naming checks above still run.
    execute_process(
        COMMAND "${CLANG_FORMAT_EXE}" --version
        OUTPUT_VARIABLE CLANG_FORMAT_VERSION
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    if(NOT CLANG_FORMAT_VERSION MATCHES "version ${CLANG_FORMAT_REQUIRED_MAJOR}[.]")
        message(WARNING
            "Skipping clang-format check: ${CLANG_FORMAT_EXE} is not clang-format ${CLANG_FORMAT_REQUIRED_MAJOR} "
            "(${CLANG_FORMAT_VERSION}). Install clang-format 22.1.3 and reconfigure with -DPLANA_CLANG_FORMAT_EXE=<path>.")
        return()
    endif()
    execute_process(
        COMMAND "${CLANG_FORMAT_EXE}" --dry-run --Werror ${ALL_CODE_FILES}
        WORKING_DIRECTORY "${SOURCE_ROOT}"
        RESULT_VARIABLE FORMAT_RESULT
    )
    if(NOT FORMAT_RESULT EQUAL 0)
        message(FATAL_ERROR
            "clang-format style violation(s) detected. Run clang-format -i on modified files.")
    endif()
endif()
