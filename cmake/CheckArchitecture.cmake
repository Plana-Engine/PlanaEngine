# Enforces PlanaEngine architecture rules that are not code style: public header isolation (AGENTS.md rule
# `header-isolation`), no Plana*/plana_* type prefixes (rule `names`), interface-only inheritance (rule
# `interface-only-inheritance`), no bare EntityId in components (rule `ecs-state-placement`), no
# engine timer/job/file/process/platform headers or engine log macros in games/* (rule `multiplayer-ready`), no Vulkan outside engine/rhi/src
# (rule `vulkan-in-rhi`), no nlohmann/json outside engine/core/src, log categories matching the module folder, plus
# `OutError` parameters (rule `exception-boundary`), markers that turn off the function-size check, reflected field names, milestone labels in code and fixed temp paths in tests,
# the feature-module headers render_extract includes, and the module table and diagram of docs/ARCHITECTURE.md.
# Runs as CTest `plana_architecture_check`, independent of PLANA_ENFORCE_STYLE.
# Usage: cmake -DSOURCE_ROOT=<repo> -P cmake/CheckArchitecture.cmake
cmake_minimum_required(VERSION 3.25)

if(NOT DEFINED SOURCE_ROOT)
    message(FATAL_ERROR "SOURCE_ROOT must be provided to CheckArchitecture.cmake")
endif()
include("${CMAKE_CURRENT_LIST_DIR}/ModuleDependencies.cmake")

# Every line of a file as one list element. CMake keeps a list together inside an unclosed "[" and splits it at ";", so
# those characters are swapped out; plana_restore_line(LINE) puts them back in the loop.
function(plana_read_lines OUT_VAR FILE_PATH)
    file(READ "${FILE_PATH}" TEXT)
    string(REPLACE ";" "<semicolon>" TEXT "${TEXT}")
    string(REPLACE "[" "<open>" TEXT "${TEXT}")
    string(REPLACE "]" "<close>" TEXT "${TEXT}")
    string(REPLACE "\n" ";" TEXT "${TEXT}")
    set(${OUT_VAR} "${TEXT}" PARENT_SCOPE)
endfunction()

macro(plana_restore_line LINE_VAR)
    string(REPLACE "<semicolon>" ";" ${LINE_VAR} "${${LINE_VAR}}")
    string(REPLACE "<open>" "[" ${LINE_VAR} "${${LINE_VAR}}")
    string(REPLACE "<close>" "]" ${LINE_VAR} "${${LINE_VAR}}")
endmacro()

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
    "${SOURCE_ROOT}/games/*.h"
    "${SOURCE_ROOT}/games/*.hpp"
    "${SOURCE_ROOT}/games/*.cpp"
    "${SOURCE_ROOT}/games/*.cc"
    "${SOURCE_ROOT}/games/*.cxx"
    "${SOURCE_ROOT}/tests/*.h"
    "${SOURCE_ROOT}/tests/*.hpp"
    "${SOURCE_ROOT}/tests/*.cpp"
    "${SOURCE_ROOT}/tests/*.cc"
    "${SOURCE_ROOT}/tests/*.cxx"
)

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
    "^[ \t]*#[ \t]*include[ \t]*[<\"](Windows\\.h|windows\\.h|WinSock2\\.h|winsock2\\.h|WS2tcpip\\.h|sys/socket\\.h|SDL3/|vulkan/|vk_mem_alloc\\.h|Volk/|volk\\.h|slang\\.h|slang-com-ptr\\.h|Jolt/|fastgltf/|ufbx\\.h|stb_image|lodepng\\.h|tracy/|miniaudio\\.h|opus\\.h|opus/)([^>\"]*)[>\"]"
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
        "Public header isolation violation(s) detected (AGENTS.md rule `header-isolation`; move the OS/SDK/third-party "
        "include into the .cpp behind PIMPL or an opaque handle):\n${ISOLATION_TEXT}")
endif()

if(PREFIX_ERRORS)
    string(JOIN "\n" PREFIX_TEXT ${PREFIX_ERRORS})
    message(FATAL_ERROR
        "Forbidden Plana*/plana_* type prefix detected (AGENTS.md rule `names`; drop the prefix, the plana:: namespace "
        "already says it):\n${PREFIX_TEXT}")
endif()

# Enforce AGENTS.md rule `interface-only-inheritance`: a type may derive only from interfaces (`I[A-Z]*`), every
# derived type is `final` (no chains), no virtual inheritance, and third-party bases (Jolt, Catch2) only in
# `src/`/`tests/` adapters. Base clauses must stay on the declaration line so this check sees them.
set(INHERITANCE_ERRORS "")
set(DERIVED_DECL_REGEX
    "^[ \t]*(class|struct)[ \t]+[A-Za-z_][A-Za-z0-9_]*(<[^>]*>)?([ \t]+final)?[ \t]*:([^:]|$)"
)
set(DETACHED_BASE_REGEX "^[ \t]*:[ \t]*(public|protected|private|virtual)[ \t]")
set(THIRD_PARTY_BASE_REGEX "^(::)?(JPH|Catch)::")
foreach(FILE_PATH IN LISTS ALL_CODE_FILES)
    file(STRINGS "${FILE_PATH}" DERIVED_LINES REGEX "${DERIVED_DECL_REGEX}")
    file(STRINGS "${FILE_PATH}" DETACHED_LINES REGEX "${DETACHED_BASE_REGEX}")
    foreach(BAD_LINE IN LISTS DETACHED_LINES)
        list(APPEND INHERITANCE_ERRORS "  - ${FILE_PATH}: ${BAD_LINE} (keep the base clause on the declaration line)")
    endforeach()

    set(IS_ADAPTER_LOCATION FALSE)
    file(RELATIVE_PATH RELATIVE_FILE "${SOURCE_ROOT}" "${FILE_PATH}")
    if(RELATIVE_FILE MATCHES "^(engine|tools|games)/[^/]+/src/|^tests/")
        set(IS_ADAPTER_LOCATION TRUE)
    endif()

    foreach(DECL_LINE IN LISTS DERIVED_LINES)
        if(NOT DECL_LINE MATCHES "^[ \t]*(class|struct)[ \t]+[A-Za-z_][A-Za-z0-9_]*(<[^>]*>)?[ \t]+final[ \t]*:")
            list(APPEND INHERITANCE_ERRORS "  - ${FILE_PATH}: ${DECL_LINE} (derived type must be final)")
        endif()

        string(FIND "${DECL_LINE}" ":" BASE_COLON)
        math(EXPR BASE_START "${BASE_COLON} + 1")
        string(SUBSTRING "${DECL_LINE}" ${BASE_START} -1 BASE_CLAUSE)
        string(REGEX REPLACE "[ \t]*\\{.*$" "" BASE_CLAUSE "${BASE_CLAUSE}")
        set(PREVIOUS_CLAUSE "")
        while(NOT BASE_CLAUSE STREQUAL PREVIOUS_CLAUSE)
            set(PREVIOUS_CLAUSE "${BASE_CLAUSE}")
            string(REGEX REPLACE "<[^<>]*>" "" BASE_CLAUSE "${BASE_CLAUSE}")
        endwhile()
        string(REPLACE "," ";" BASE_LIST "${BASE_CLAUSE}")

        foreach(BASE IN LISTS BASE_LIST)
            if(BASE MATCHES "(^|[ \t])virtual([ \t]|$)")
                list(APPEND INHERITANCE_ERRORS "  - ${FILE_PATH}: ${DECL_LINE} (virtual inheritance is not allowed)")
            endif()
            string(REGEX REPLACE "(^|[ \t])(public|protected|private|virtual)([ \t]|$)" " " BASE "${BASE}")
            string(STRIP "${BASE}" BASE)
            string(REGEX REPLACE "^.*::" "" BASE_NAME "${BASE}")
            if(BASE_NAME MATCHES "^I[A-Z][A-Za-z0-9]*$")
                continue()
            endif()
            if(IS_ADAPTER_LOCATION AND BASE MATCHES "${THIRD_PARTY_BASE_REGEX}")
                continue()
            endif()
            list(APPEND INHERITANCE_ERRORS
                "  - ${FILE_PATH}: ${DECL_LINE} (base '${BASE}' is not an I* interface or an allowed third-party adapter base)")
        endforeach()
    endforeach()
endforeach()

if(INHERITANCE_ERRORS)
    string(JOIN "\n" INHERITANCE_TEXT ${INHERITANCE_ERRORS})
    message(FATAL_ERROR
        "Inheritance rule violation(s) detected (AGENTS.md rule `interface-only-inheritance`). Derive only from I* "
        "interfaces, make every derived type final and keep the base clause on the declaration line so this check "
        "sees it:\n${INHERITANCE_TEXT}")
endif()

# Enforce AGENTS.md rule `multiplayer-ready` for game code: games/* may not include the engine's timer, job, file,
# process or platform headers or use core::Timer; time comes from the world::FixedTime resource. Game code logs only
# through plana/gameplay/GameLog.h, so its lines always carry the Game log category. Standard-library clock, thread,
# file and random calls are checked by clang-tidy custom-game-nondeterministic-call (cmake/ClangTidyCustomChecks.yaml).
file(GLOB_RECURSE GAME_CODE_FILES
    LIST_DIRECTORIES false
    "${SOURCE_ROOT}/games/*.h"
    "${SOURCE_ROOT}/games/*.hpp"
    "${SOURCE_ROOT}/games/*.cpp"
    "${SOURCE_ROOT}/games/*.cc"
    "${SOURCE_ROOT}/games/*.cxx"
)
set(GAME_FORBIDDEN_INCLUDE_REGEX
    "^[ \t]*#[ \t]*include[ \t]*[<\"](plana/core/Timer\\.h|plana/core/JobPool\\.h|plana/platform/FileSystem\\.h|plana/platform/FileWatcher\\.h|plana/platform/Process\\.h|plana/platform/Platform\\.h|plana/core/Log\\.h)[>\"]"
)
set(GAME_FORBIDDEN_CALL_REGEX
    "(^|[^A-Za-z0-9_])(core::Timer|PLANA_LOG_[A-Z]+)([^A-Za-z0-9_]|$)"
)
set(GAME_CODE_ERRORS "")
foreach(GAME_PATH IN LISTS GAME_CODE_FILES)
    file(STRINGS "${GAME_PATH}" GAME_BAD_INCLUDES REGEX "${GAME_FORBIDDEN_INCLUDE_REGEX}")
    foreach(BAD_LINE IN LISTS GAME_BAD_INCLUDES)
        list(APPEND GAME_CODE_ERRORS "  - ${GAME_PATH}: ${BAD_LINE}")
    endforeach()
    file(STRINGS "${GAME_PATH}" GAME_BAD_CALLS REGEX "${GAME_FORBIDDEN_CALL_REGEX}")
    foreach(BAD_LINE IN LISTS GAME_BAD_CALLS)
        list(APPEND GAME_CODE_ERRORS "  - ${GAME_PATH}: ${BAD_LINE}")
    endforeach()
endforeach()

if(GAME_CODE_ERRORS)
    string(JOIN "\n" GAME_CODE_TEXT ${GAME_CODE_ERRORS})
    message(FATAL_ERROR
        "Game code uses an engine timer, job, file, process or platform header, core::Timer or an engine log macro "
        "(AGENTS.md rule `multiplayer-ready`; read the world::FixedTime resource for time and PLANA_GAME_LOG_* from "
        "plana/gameplay/GameLog.h for logging):\n${GAME_CODE_TEXT}")
endif()

set(GAME_PREFAB_PATH_REGEX "(\\.prefab\\.json|PrefabPath[ \t]*[({])")
set(GAME_PREFAB_PATH_ERRORS "")
foreach(GAME_PATH IN LISTS GAME_CODE_FILES)
    file(STRINGS "${GAME_PATH}" GAME_PREFAB_LINES REGEX "${GAME_PREFAB_PATH_REGEX}")
    foreach(BAD_LINE IN LISTS GAME_PREFAB_LINES)
        list(APPEND GAME_PREFAB_PATH_ERRORS "  - ${GAME_PATH}: ${BAD_LINE}")
    endforeach()
endforeach()
if(GAME_PREFAB_PATH_ERRORS)
    string(JOIN "\n" GAME_PREFAB_PATH_TEXT ${GAME_PREFAB_PATH_ERRORS})
    message(FATAL_ERROR
        "Game code spells a prefab path. Include \"plana/games/<game>/Prefabs.h\" and call the generated function "
        "(prefabs::ProjectileBall(), prefabs::engine::... for engine://prefabs/), which the build makes from the "
        "prefabs/ folders:\n${GAME_PREFAB_PATH_TEXT}")
endif()

file(GLOB_RECURSE COMPONENT_HEADERS
    LIST_DIRECTORIES false
    "${SOURCE_ROOT}/engine/*.h"
    "${SOURCE_ROOT}/engine/*.cpp"
    "${SOURCE_ROOT}/games/*.h"
    "${SOURCE_ROOT}/games/*.cpp"
)
set(ENTITY_ID_MEMBER_ERRORS "")
foreach(HDR_PATH IN LISTS COMPONENT_HEADERS)
    plana_read_lines(HDR_LINES "${HDR_PATH}")
    set(CURRENT_COMPONENT "")
    foreach(HDR_LINE IN LISTS HDR_LINES)
        plana_restore_line(HDR_LINE)
        if(HDR_LINE MATCHES "^struct ([A-Za-z0-9_]+Component)( final)?[ \t]*\\{")
            set(CURRENT_COMPONENT "${CMAKE_MATCH_1}")
        elseif(HDR_LINE MATCHES "^};")
            set(CURRENT_COMPONENT "")
        elseif(CURRENT_COMPONENT AND NOT HDR_LINE MATCHES "^[ \t]*//" AND HDR_LINE MATCHES "(^|[^A-Za-z0-9_])EntityId([^A-Za-z0-9_]|$)")
            list(APPEND ENTITY_ID_MEMBER_ERRORS "  - ${HDR_PATH} (${CURRENT_COMPONENT}): ${HDR_LINE}")
        endif()
    endforeach()
endforeach()

if(ENTITY_ID_MEMBER_ERRORS)
    string(JOIN "\n" ENTITY_ID_MEMBER_TEXT ${ENTITY_ID_MEMBER_ERRORS})
    message(FATAL_ERROR
        "Component stores a bare EntityId (AGENTS.md rule `ecs-state-placement`; use world::EntityRef):\n${ENTITY_ID_MEMBER_TEXT}")
endif()

# Enforce AGENTS.md rule `vulkan-in-rhi`: only `engine/rhi/src/` touches Vulkan, so a later DX12/Metal/
# console backend is new code beside it there, not edits across render/runtime/tools. Outside it, no Vulkan, volk or
# VMA header, no `vk*`/`Vk*`/`VK_*`/`vma*`/`Vma*`/`volk*`/`SDL_Vulkan_*` name, and no CMake link to their targets.
# String literals and `//` comments are ignored, so "matches VkDrawIndexedIndirectCommand" notes stay allowed.
# Vulkan assumptions this check does not see, to rename when a second backend lands (do not add more): SPIR-V in the
# public rhi API (CreateShader(SpirvWords), ShaderCompiler SpirvWords/SpirvEntryPoint), WindowConfig::VulkanSurface,
# Slang [[vk::binding]]/[[vk::push_constant]] and the bindless
# layout that aliases several typed arrays on one binding, and "Vulkan 1.3" in log and CLI text.
set(VULKAN_INCLUDE_REGEX "^[ \t]*#[ \t]*include[ \t]*[<\"](vulkan/|vk_mem_alloc\\.h|Volk/|volk\\.h)")
set(VULKAN_NAME_REGEX
    "(^|[^A-Za-z0-9_])(vk[A-Z][A-Za-z0-9_]*|Vk[A-Z][A-Za-z0-9_]*|VK_[A-Z0-9_]+|vma[A-Z][A-Za-z0-9_]*|Vma[A-Z][A-Za-z0-9_]*|volk[A-Z][A-Za-z0-9_]*|SDL_Vulkan_[A-Za-z0-9_]*)([^A-Za-z0-9_]|$)"
)
set(VULKAN_CONTAINMENT_ERRORS "")
foreach(FILE_PATH IN LISTS ALL_CODE_FILES)
    file(RELATIVE_PATH RELATIVE_FILE "${SOURCE_ROOT}" "${FILE_PATH}")
    if(RELATIVE_FILE MATCHES "^engine/rhi/src/")
        continue()
    endif()
    file(STRINGS "${FILE_PATH}" VULKAN_INCLUDE_LINES REGEX "${VULKAN_INCLUDE_REGEX}")
    foreach(BAD_LINE IN LISTS VULKAN_INCLUDE_LINES)
        list(APPEND VULKAN_CONTAINMENT_ERRORS "  - ${FILE_PATH}: ${BAD_LINE}")
    endforeach()
    file(STRINGS "${FILE_PATH}" VULKAN_NAME_LINES REGEX "${VULKAN_NAME_REGEX}")
    if(NOT VULKAN_NAME_LINES)
        continue()
    endif()
    plana_read_lines(FILE_LINES "${FILE_PATH}")
    foreach(CANDIDATE_LINE IN LISTS FILE_LINES)
        plana_restore_line(CANDIDATE_LINE)
        string(REGEX REPLACE "\"([^\"\\\\]|\\\\.)*\"" "\"\"" CODE_ONLY "${CANDIDATE_LINE}")
        string(REGEX REPLACE "//.*$" "" CODE_ONLY "${CODE_ONLY}")
        if(CODE_ONLY MATCHES "${VULKAN_NAME_REGEX}")
            list(APPEND VULKAN_CONTAINMENT_ERRORS "  - ${FILE_PATH}: ${CANDIDATE_LINE}")
        endif()
    endforeach()
endforeach()

file(GLOB_RECURSE BUILD_SCRIPT_FILES
    LIST_DIRECTORIES false
    "${SOURCE_ROOT}/engine/*CMakeLists.txt"
    "${SOURCE_ROOT}/engine/*.cmake"
    "${SOURCE_ROOT}/tools/*CMakeLists.txt"
    "${SOURCE_ROOT}/tools/*.cmake"
    "${SOURCE_ROOT}/games/*CMakeLists.txt"
    "${SOURCE_ROOT}/games/*.cmake"
    "${SOURCE_ROOT}/tests/*CMakeLists.txt"
    "${SOURCE_ROOT}/tests/*.cmake"
)
foreach(SCRIPT_PATH IN LISTS BUILD_SCRIPT_FILES)
    if(SCRIPT_PATH STREQUAL "${SOURCE_ROOT}/engine/rhi/CMakeLists.txt")
        continue()
    endif()
    file(STRINGS "${SCRIPT_PATH}" VULKAN_LINK_LINES REGEX "(Vulkan::|volk::|VulkanMemoryAllocator)")
    foreach(BAD_LINE IN LISTS VULKAN_LINK_LINES)
        list(APPEND VULKAN_CONTAINMENT_ERRORS "  - ${SCRIPT_PATH}: ${BAD_LINE}")
    endforeach()
endforeach()

if(VULKAN_CONTAINMENT_ERRORS)
    string(JOIN "\n" VULKAN_CONTAINMENT_TEXT ${VULKAN_CONTAINMENT_ERRORS})
    message(FATAL_ERROR
        "Vulkan used outside engine/rhi/src (AGENTS.md rule `vulkan-in-rhi`; add an rhi:: type or call instead):\n"
        "${VULKAN_CONTAINMENT_TEXT}")
endif()

set(NLOHMANN_INCLUDE_REGEX "^[ \t]*#[ \t]*include[ \t]*[<\"]nlohmann/")
set(NLOHMANN_ERRORS "")
foreach(FILE_PATH IN LISTS ALL_CODE_FILES)
    file(RELATIVE_PATH RELATIVE_FILE "${SOURCE_ROOT}" "${FILE_PATH}")
    if(RELATIVE_FILE MATCHES "^engine/core/src/")
        continue()
    endif()
    file(STRINGS "${FILE_PATH}" NLOHMANN_LINES REGEX "${NLOHMANN_INCLUDE_REGEX}")
    foreach(BAD_LINE IN LISTS NLOHMANN_LINES)
        list(APPEND NLOHMANN_ERRORS "  - ${RELATIVE_FILE}: ${BAD_LINE}")
    endforeach()
endforeach()
if(NLOHMANN_ERRORS)
    string(JOIN "\n" NLOHMANN_TEXT ${NLOHMANN_ERRORS})
    message(FATAL_ERROR
        "nlohmann/json included outside engine/core/src (use plana::core::Json from plana/core/Json.h):\n"
        "${NLOHMANN_TEXT}")
endif()

set(LITERAL_TICK_REGEX "[*/][ \t]*60(\\.0*)?[fFuUlL]*([^0-9.xXA-Za-z_]|$)")
set(LITERAL_TICK_ERRORS "")
foreach(FILE_PATH IN LISTS ALL_CODE_FILES)
    file(RELATIVE_PATH REL_PATH "${SOURCE_ROOT}" "${FILE_PATH}")
    if(REL_PATH MATCHES "^tests/")
        continue()
    endif()
    file(STRINGS "${FILE_PATH}" LITERAL_TICK_LINES REGEX "${LITERAL_TICK_REGEX}")
    foreach(BAD_LINE IN LISTS LITERAL_TICK_LINES)
        string(REGEX REPLACE "//.*$" "" CODE_PART "${BAD_LINE}")
        if(CODE_PART MATCHES "${LITERAL_TICK_REGEX}")
            string(STRIP "${BAD_LINE}" BAD_LINE)
            list(APPEND LITERAL_TICK_ERRORS "  - ${REL_PATH}: ${BAD_LINE}")
        endif()
    endforeach()
endforeach()
if(LITERAL_TICK_ERRORS)
    string(JOIN "\n" LITERAL_TICK_TEXT ${LITERAL_TICK_ERRORS})
    message(FATAL_ERROR
        "A literal 60 as a tick rate (AGENTS.md rule `tick-rate-from-time`): read the step from world::FixedTime, use "
        "core::DefaultFixedTickSec outside a tick, or name a 60 that is not the tick rate (constexpr f32 ...Hz, "
        "constexpr f32 SecPerMinute = 60.0f):\n"
        "${LITERAL_TICK_TEXT}")
endif()

set(OUT_ERROR_ERRORS "")
foreach(FILE_PATH IN LISTS ALL_CODE_FILES)
    file(RELATIVE_PATH REL_PATH "${SOURCE_ROOT}" "${FILE_PATH}")
    if(REL_PATH MATCHES "^tests/")
        continue()
    endif()
    file(STRINGS "${FILE_PATH}" OUT_ERROR_LINES REGEX "std::string&[ \t]*Out[A-Za-z]*Error")
    foreach(BAD_LINE IN LISTS OUT_ERROR_LINES)
        string(STRIP "${BAD_LINE}" BAD_LINE)
        list(APPEND OUT_ERROR_ERRORS "  - ${REL_PATH}: ${BAD_LINE}")
    endforeach()
endforeach()
if(OUT_ERROR_ERRORS)
    string(JOIN "\n" OUT_ERROR_TEXT ${OUT_ERROR_ERRORS})
    message(FATAL_ERROR
        "A failing call returns core::Result<T> (plana/core/Result.h): return core::Fail(core::ErrorCode::..., Message) "
        "instead of bool with a `std::string& OutError` out-parameter (AGENTS.md rule `exception-boundary`):\n"
        "${OUT_ERROR_TEXT}")
endif()

set(FILE_WRITE_ERRORS "")
foreach(FILE_PATH IN LISTS ALL_CODE_FILES)
    file(RELATIVE_PATH REL_PATH "${SOURCE_ROOT}" "${FILE_PATH}")
    if(REL_PATH MATCHES "^(tests|engine/platform)/|/tests/")
        continue()
    endif()
    file(STRINGS "${FILE_PATH}" FILE_WRITE_LINES REGEX "std::ofstream")
    foreach(BAD_LINE IN LISTS FILE_WRITE_LINES)
        string(STRIP "${BAD_LINE}" BAD_LINE)
        list(APPEND FILE_WRITE_ERRORS "  - ${REL_PATH}: ${BAD_LINE}")
    endforeach()
endforeach()
if(FILE_WRITE_ERRORS)
    string(JOIN "\n" FILE_WRITE_TEXT ${FILE_WRITE_ERRORS})
    message(FATAL_ERROR
        "A std::ofstream does not say that a write failed unless every caller asks. Write files with "
        "platform::WriteFileAtomic or AppendToFile (plana/platform/FileUtility.h), which return core::Result "
        "(AGENTS.md rule `exception-boundary`):\n"
        "${FILE_WRITE_TEXT}")
endif()

# AGENTS.md rule `function-size`: clang-tidy caps functions at 200 lines, and no comment may turn that off.
set(FUNCTION_SIZE_ERRORS "")
foreach(FILE_PATH IN LISTS ALL_CODE_FILES)
    file(STRINGS "${FILE_PATH}" MARKER_LINES REGEX "NOLINT[A-Z]*\\([^)]*readability-function-size")
    if(MARKER_LINES)
        list(APPEND FUNCTION_SIZE_ERRORS "  - ${FILE_PATH}")
    endif()
endforeach()
if(FUNCTION_SIZE_ERRORS)
    string(JOIN "\n" FUNCTION_SIZE_TEXT ${FUNCTION_SIZE_ERRORS})
    message(FATAL_ERROR
        "NOLINT marker for readability-function-size (AGENTS.md rule `function-size`). Split the long function into "
        "named steps instead: move the code unchanged first, and put locals the steps share into a work struct "
        "(GltfCookJob):\n${FUNCTION_SIZE_TEXT}")
endif()

# A cast to void or std::ignore hides an answer the caller must handle.
set(DISCARD_ERRORS "")
foreach(FILE_PATH IN LISTS ALL_CODE_FILES)
    file(STRINGS "${FILE_PATH}" DISCARD_LINES REGEX "\\([ \t]*void[ \t]*\\)|static_cast<void>|std::ignore")
    foreach(DISCARD_LINE IN LISTS DISCARD_LINES)
        file(RELATIVE_PATH REL_PATH "${SOURCE_ROOT}" "${FILE_PATH}")
        string(STRIP "${DISCARD_LINE}" DISCARD_LINE)
        list(APPEND DISCARD_ERRORS "  - ${REL_PATH}: ${DISCARD_LINE}")
    endforeach()
endforeach()
if(DISCARD_ERRORS)
    string(JOIN "\n" DISCARD_TEXT ${DISCARD_ERRORS})
    message(FATAL_ERROR
        "An answer is thrown away. Pass a failure up or log it; when no caller needs the answer, make the function "
        "return void; mark a parameter only some builds use [[maybe_unused]]:\n${DISCARD_TEXT}")
endif()

# A bool return reports success or a fact the caller asked for, so ignoring it is a bug: every bool function declared
# in a header is [[nodiscard]].
set(NODISCARD_ERRORS "")
foreach(FILE_PATH IN LISTS ALL_CODE_FILES)
    if(NOT FILE_PATH MATCHES "\\.h$")
        continue()
    endif()
    file(STRINGS "${FILE_PATH}" BOOL_DECL_LINES REGEX "^[ \t]*((static|virtual|inline|constexpr|friend)[ \t]+)*bool[ \t]+[A-Z][A-Za-z0-9_]*\\(")
    foreach(BOOL_DECL_LINE IN LISTS BOOL_DECL_LINES)
        file(RELATIVE_PATH REL_PATH "${SOURCE_ROOT}" "${FILE_PATH}")
        string(STRIP "${BOOL_DECL_LINE}" BOOL_DECL_LINE)
        list(APPEND NODISCARD_ERRORS "  - ${REL_PATH}: ${BOOL_DECL_LINE}")
    endforeach()
endforeach()
if(NODISCARD_ERRORS)
    string(JOIN "\n" NODISCARD_TEXT ${NODISCARD_ERRORS})
    message(FATAL_ERROR
        "bool functions declared in headers must start with [[nodiscard]] so an ignored failure does not compile:\n"
        "${NODISCARD_TEXT}")
endif()

# A NOLINT marker must name a clang-tidy check that .clang-tidy enables (or a custom check in
# cmake/ClangTidyCustomChecks.yaml); otherwise it silences nothing and suggests a check that is not running.
file(READ "${SOURCE_ROOT}/.clang-tidy" CLANG_TIDY_TEXT)
string(REGEX MATCH "Checks: >\n([^W]*)WarningsAsErrors" CLANG_TIDY_CHECKS_BLOCK "${CLANG_TIDY_TEXT}")
string(REGEX MATCHALL "-?[a-z*][a-z0-9.*-]*" CLANG_TIDY_CHECK_PATTERNS "${CMAKE_MATCH_1}")
file(READ "${SOURCE_ROOT}/cmake/ClangTidyCustomChecks.yaml" CUSTOM_CHECKS_TEXT)
set(NOLINT_ERRORS "")
foreach(FILE_PATH IN LISTS ALL_CODE_FILES)
    file(STRINGS "${FILE_PATH}" NOLINT_LINES REGEX "NOLINT(NEXTLINE|BEGIN)?\\(")
    foreach(NOLINT_LINE IN LISTS NOLINT_LINES)
        string(REGEX MATCH "NOLINT(NEXTLINE|BEGIN)?\\(([^)]*)\\)" NOLINT_MATCH "${NOLINT_LINE}")
        string(REPLACE "," ";" NOLINT_CHECKS "${CMAKE_MATCH_2}")
        foreach(NOLINT_CHECK IN LISTS NOLINT_CHECKS)
            string(STRIP "${NOLINT_CHECK}" NOLINT_CHECK)
            set(CHECK_ENABLED FALSE)
            if(NOLINT_CHECK MATCHES "^custom-")
                string(FIND "${CUSTOM_CHECKS_TEXT}" "${NOLINT_CHECK}" CUSTOM_INDEX)
                if(CUSTOM_INDEX GREATER -1)
                    set(CHECK_ENABLED TRUE)
                endif()
            else()
                # Later patterns win, as in clang-tidy: "bugprone-*" enables, "-bugprone-x" disables again.
                foreach(PATTERN IN LISTS CLANG_TIDY_CHECK_PATTERNS)
                    set(PATTERN_ENABLES TRUE)
                    if(PATTERN MATCHES "^-")
                        set(PATTERN_ENABLES FALSE)
                        string(SUBSTRING "${PATTERN}" 1 -1 PATTERN)
                    endif()
                    string(REPLACE "." "\\." PATTERN_REGEX "${PATTERN}")
                    string(REPLACE "*" ".*" PATTERN_REGEX "${PATTERN_REGEX}")
                    if(NOLINT_CHECK MATCHES "^${PATTERN_REGEX}$")
                        set(CHECK_ENABLED ${PATTERN_ENABLES})
                    endif()
                endforeach()
            endif()
            if(NOT CHECK_ENABLED)
                file(RELATIVE_PATH REL_PATH "${SOURCE_ROOT}" "${FILE_PATH}")
                list(APPEND NOLINT_ERRORS "  - ${REL_PATH}: NOLINT(${NOLINT_CHECK})")
            endif()
        endforeach()
    endforeach()
endforeach()
if(NOLINT_ERRORS)
    string(JOIN "\n" NOLINT_ERROR_TEXT ${NOLINT_ERRORS})
    message(FATAL_ERROR
        "NOLINT markers name clang-tidy checks that .clang-tidy does not enable, so they silence nothing. "
        "Delete the marker (or enable the check in .clang-tidy):\n${NOLINT_ERROR_TEXT}")
endif()

set(FIELD_NAME_ERRORS "")
set(FIELD_CALL_REGEX "\\.(Enum)?Field\\(")
set(FIELD_NAME_REGEX
    "\\.(Enum)?Field\\([ \t\r\n]*\"([^\"]*)\"[ \t\r\n]*,[ \t\r\n]*&[A-Za-z0-9_:]+::([A-Za-z0-9_]+)([ \t\r\n]*,[ \t\r\n]*&[A-Za-z0-9_:]+::([A-Za-z0-9_]+))?")
# Fields shared by several members of one struct type: Name("Member") puts the outer member's name in front.
set(SHARED_FIELD_NAME_REGEX
    "\\.(Enum)?Field\\(Name\\(\"([^\"]*)\"\\),[ \t\r\n]*[A-Za-z]+,[ \t\r\n]*&[A-Za-z0-9_:]+::([A-Za-z0-9_]+)")
foreach(FILE_PATH IN LISTS ALL_CODE_FILES)
    file(READ "${FILE_PATH}" FILE_TEXT)
    string(REGEX MATCHALL "${FIELD_CALL_REGEX}" FIELD_CALLS "${FILE_TEXT}")
    if(NOT FIELD_CALLS)
        continue()
    endif()
    list(LENGTH FIELD_CALLS FIELD_CALL_COUNT)
    string(REGEX MATCHALL "${FIELD_NAME_REGEX}" FIELD_MATCHES "${FILE_TEXT}")
    string(REGEX MATCHALL "${SHARED_FIELD_NAME_REGEX}" SHARED_FIELD_MATCHES "${FILE_TEXT}")
    list(LENGTH FIELD_MATCHES FIELD_MATCH_COUNT)
    list(LENGTH SHARED_FIELD_MATCHES SHARED_FIELD_MATCH_COUNT)
    math(EXPR FIELD_MATCH_COUNT "${FIELD_MATCH_COUNT} + ${SHARED_FIELD_MATCH_COUNT}")
    if(NOT FIELD_MATCH_COUNT EQUAL FIELD_CALL_COUNT)
        list(APPEND FIELD_NAME_ERRORS
            "  - ${FILE_PATH}: ${FIELD_CALL_COUNT} .Field()/.EnumField() calls but only ${FIELD_MATCH_COUNT} start with "
            "a \"Name\" literal followed by a &Type::Member pointer")
    endif()
    foreach(FIELD_MATCH IN LISTS FIELD_MATCHES SHARED_FIELD_MATCHES)
        if(FIELD_MATCH MATCHES "Field\\(Name\\(")
            string(REGEX MATCH "${SHARED_FIELD_NAME_REGEX}" UNUSED "${FIELD_MATCH}")
        else()
            string(REGEX MATCH "${FIELD_NAME_REGEX}" UNUSED "${FIELD_MATCH}")
        endif()
        set(GIVEN_NAME "${CMAKE_MATCH_2}")
        set(MEMBER_PATH "${CMAKE_MATCH_3}")
        if(CMAKE_MATCH_5)
            set(MEMBER_PATH "${CMAKE_MATCH_3}.${CMAKE_MATCH_5}")
        endif()
        if(NOT GIVEN_NAME STREQUAL MEMBER_PATH)
            list(APPEND FIELD_NAME_ERRORS "  - ${FILE_PATH}: \"${GIVEN_NAME}\" names member ${MEMBER_PATH}")
        endif()
    endforeach()
endforeach()
if(FIELD_NAME_ERRORS)
    string(JOIN "\n" FIELD_NAME_TEXT ${FIELD_NAME_ERRORS})
    message(FATAL_ERROR
        "Reflected field names must equal the member they point at, because the name is also the JSON key "
        "(AGENTS.md rule `json-keys-from-names`):\n${FIELD_NAME_TEXT}")
endif()

# AGENTS.md rule `source-conventions`: axis, handedness and unit conversions from foreign formats (MMD, Unity,
# -Z-facing glTF) live only in tools/cooker/include/plana/cooker/SourceConventions.h. Elsewhere in the cooker a
# unary minus on a vector component or a bare MmdUnitToMeters is a hand-rolled conversion.
set(SOURCE_CONVENTION_ERRORS "")
file(GLOB_RECURSE COOKER_CODE_FILES
    LIST_DIRECTORIES false
    "${SOURCE_ROOT}/tools/cooker/*.h"
    "${SOURCE_ROOT}/tools/cooker/*.cpp"
)
set(SIGN_FLIP_REGEX "(^|[^]A-Za-z0-9_)])-[A-Za-z_][A-Za-z0-9_>.-]*(\\.[xyz]|\\[[012]\\])([^A-Za-z0-9_]|$)")
foreach(FILE_PATH IN LISTS COOKER_CODE_FILES)
    if(FILE_PATH STREQUAL "${SOURCE_ROOT}/tools/cooker/include/plana/cooker/SourceConventions.h")
        continue()
    endif()
    plana_read_lines(COOKER_LINES "${FILE_PATH}")
    foreach(CANDIDATE_LINE IN LISTS COOKER_LINES)
        plana_restore_line(CANDIDATE_LINE)
        string(REGEX REPLACE "\"([^\"\\\\]|\\\\.)*\"" "\"\"" CODE_ONLY "${CANDIDATE_LINE}")
        string(REGEX REPLACE "//.*$" "" CODE_ONLY "${CODE_ONLY}")
        string(REPLACE "conventions::MmdUnitToMeters" "" CODE_WITHOUT_QUALIFIED "${CODE_ONLY}")
        if(CODE_ONLY MATCHES "${SIGN_FLIP_REGEX}" OR CODE_ONLY MATCHES "CanonicalZero\\(-"
           OR CODE_WITHOUT_QUALIFIED MATCHES "MmdUnitToMeters")
            list(APPEND SOURCE_CONVENTION_ERRORS "  - ${FILE_PATH}: ${CANDIDATE_LINE}")
        endif()
    endforeach()
endforeach()
if(SOURCE_CONVENTION_ERRORS)
    string(JOIN "\n" SOURCE_CONVENTION_TEXT ${SOURCE_CONVENTION_ERRORS})
    message(FATAL_ERROR
        "Axis/handedness/unit conversion outside SourceConventions.h (AGENTS.md rule `source-conventions`; add or use "
        "a conventions:: function and a known answer in tests/cooker/TestSourceConventions.cpp):\n${SOURCE_CONVENTION_TEXT}")
endif()

file(GLOB_RECURSE MILESTONE_SCAN_FILES
    LIST_DIRECTORIES false
    "${SOURCE_ROOT}/engine/*.h"
    "${SOURCE_ROOT}/engine/*.cpp"
    "${SOURCE_ROOT}/engine/*.slang"
    "${SOURCE_ROOT}/engine/*CMakeLists.txt"
    "${SOURCE_ROOT}/tools/*.h"
    "${SOURCE_ROOT}/tools/*.cpp"
    "${SOURCE_ROOT}/tools/*CMakeLists.txt"
    "${SOURCE_ROOT}/games/*.h"
    "${SOURCE_ROOT}/games/*.cpp"
    "${SOURCE_ROOT}/games/*.json"
    "${SOURCE_ROOT}/games/*.md"
    "${SOURCE_ROOT}/games/*CMakeLists.txt"
    "${SOURCE_ROOT}/tests/*.h"
    "${SOURCE_ROOT}/tests/*.cpp"
    "${SOURCE_ROOT}/tests/*.py"
    "${SOURCE_ROOT}/tests/*CMakeLists.txt"
    "${SOURCE_ROOT}/scripts/*.py"
    "${SOURCE_ROOT}/scripts/*.ps1"
    "${SOURCE_ROOT}/scripts/*.sh"
    "${SOURCE_ROOT}/scripts/*.bat"
    "${SOURCE_ROOT}/cmake/*.cmake"
    "${SOURCE_ROOT}/docs/research/*.md"
)
set(MILESTONE_LABEL_REGEX "(//|#|\")[^\n]*(^|[^A-Za-z0-9_])M[0-9][0-9]?([^A-Za-z0-9_]|$)")
set(MILESTONE_NAME_REGEX "(^|[^A-Za-z0-9])m[0-9][0-9]?[_-][A-Za-z]|[a-z]M[0-9][0-9]?[A-Z_]|\\[m[0-9][0-9]?\\]")
set(MILESTONE_PROSE_REGEX "(^|[^A-Za-z0-9_])M[0-9][0-9]?([^A-Za-z0-9_]|$)")
set(MILESTONE_LABEL_ERRORS "")
foreach(FILE_PATH IN LISTS MILESTONE_SCAN_FILES)
    if(FILE_PATH MATCHES "/(cmake/CheckArchitecture\\.cmake|scripts/content/migrate_scenes\\.py|tests/scripts/test_migrate_scenes\\.py)$")
        continue()
    endif()
    file(RELATIVE_PATH RELATIVE_FILE "${SOURCE_ROOT}" "${FILE_PATH}")
    if(RELATIVE_FILE MATCHES "(^|[/_-])[mM][0-9][0-9]?[_.-]|[a-z]M[0-9][0-9]?[._]")
        list(APPEND MILESTONE_LABEL_ERRORS "  - file name ${RELATIVE_FILE}")
    endif()
    if(RELATIVE_FILE MATCHES "^docs/research/")
        file(STRINGS "${FILE_PATH}" MILESTONE_LINES REGEX "${MILESTONE_PROSE_REGEX}")
    else()
        file(STRINGS "${FILE_PATH}" MILESTONE_LINES REGEX "${MILESTONE_LABEL_REGEX}|${MILESTONE_NAME_REGEX}")
    endif()
    foreach(BAD_LINE IN LISTS MILESTONE_LINES)
        string(STRIP "${BAD_LINE}" BAD_LINE)
        list(APPEND MILESTONE_LABEL_ERRORS "  - ${RELATIVE_FILE}: ${BAD_LINE}")
    endforeach()
endforeach()
if(MILESTONE_LABEL_ERRORS)
    string(JOIN "\n" MILESTONE_LABEL_TEXT ${MILESTONE_LABEL_ERRORS})
    message(FATAL_ERROR
        "Name the feature instead of a ROADMAP milestone (AGENTS.md rule `no-milestone-labels`; write \"planned\" for "
        "unbuilt work; a renamed scene asset or field also needs a step in scripts/content/migrate_scenes.py):\n${MILESTONE_LABEL_TEXT}")
endif()

set(TYPE_SUFFIX_ERRORS "")
set(TYPE_SUFFIX_SYNONYM_REGEX
    "(struct|class)[ \t]+[A-Z][A-Za-z0-9]*(Parameters|Param|Configuration|Cfg|Setting|Prefs|Opts|Option|Props)[ \t\r\n{:;]")
foreach(FILE_PATH IN LISTS ALL_CODE_FILES)
    file(RELATIVE_PATH RELATIVE_FILE "${SOURCE_ROOT}" "${FILE_PATH}")
    if(RELATIVE_FILE MATCHES "^tests/")
        continue()
    endif()
    file(READ "${FILE_PATH}" FILE_TEXT)
    string(REGEX MATCHALL "${TYPE_SUFFIX_SYNONYM_REGEX}" SYNONYM_MATCHES "${FILE_TEXT}")
    foreach(SYNONYM_MATCH IN LISTS SYNONYM_MATCHES)
        string(STRIP "${SYNONYM_MATCH}" SYNONYM_MATCH)
        list(APPEND TYPE_SUFFIX_ERRORS "  - ${FILE_PATH}: '${SYNONYM_MATCH}' uses a synonym of a fixed type suffix")
    endforeach()
endforeach()
if(TYPE_SUFFIX_ERRORS)
    string(JOIN "\n" TYPE_SUFFIX_TEXT ${TYPE_SUFFIX_ERRORS})
    message(FATAL_ERROR "Type suffixes have fixed meanings (AGENTS.md rule `names`):\n${TYPE_SUFFIX_TEXT}")
endif()

set(WRITE_OWNER_ERRORS "")
foreach(FILE_PATH IN LISTS ALL_CODE_FILES)
    file(RELATIVE_PATH RELATIVE_FILE "${SOURCE_ROOT}" "${FILE_PATH}")
    file(READ "${FILE_PATH}" FILE_TEXT)
    if(FILE_TEXT MATCHES "struct [A-Za-z0-9]+WriteKey[ \t]*{" AND NOT RELATIVE_FILE MATCHES "^engine/[a-z_]+/src/")
        list(APPEND WRITE_OWNER_ERRORS
            "  - ${RELATIVE_FILE}: defines a *WriteKey, which only the owner module's src/ folder defines")
    endif()
endforeach()
if(WRITE_OWNER_ERRORS)
    string(JOIN "\n" WRITE_OWNER_TEXT ${WRITE_OWNER_ERRORS})
    message(FATAL_ERROR
        "Engine state has one writer (AGENTS.md rule `write-owner`):\n${WRITE_OWNER_TEXT}")
endif()

plana_module_dependencies(EXTRACT_FEATURE_MODULES plana::render_extract)
list(TRANSFORM EXTRACT_FEATURE_MODULES REPLACE "^plana::" "")
list(REMOVE_ITEM EXTRACT_FEATURE_MODULES core platform asset render particles world)
string(JOIN "|" EXTRACT_FEATURE_REGEX ${EXTRACT_FEATURE_MODULES})
set(EXTRACT_OWNER_ERRORS "")
foreach(FILE_PATH IN LISTS ALL_CODE_FILES)
    file(RELATIVE_PATH RELATIVE_FILE "${SOURCE_ROOT}" "${FILE_PATH}")
    if(NOT RELATIVE_FILE MATCHES "^engine/render_extract/")
        continue()
    endif()
    file(STRINGS "${FILE_PATH}" INCLUDE_LINES REGEX "^#include \"plana/(${EXTRACT_FEATURE_REGEX})/")
    foreach(INCLUDE_LINE IN LISTS INCLUDE_LINES)
        string(REGEX REPLACE "^#include \"([^\"]+)\".*$" "\\1" INCLUDED "${INCLUDE_LINE}")
        if(NOT INCLUDED MATCHES "Components?\\.h$")
            list(APPEND EXTRACT_OWNER_ERRORS "  - ${RELATIVE_FILE}: includes ${INCLUDED}")
        endif()
    endforeach()
endforeach()
if(EXTRACT_OWNER_ERRORS)
    string(JOIN "\n" EXTRACT_OWNER_TEXT ${EXTRACT_OWNER_ERRORS})
    message(FATAL_ERROR
        "render_extract reads only the feature modules' data headers (*Component.h, *Components.h); compute the value "
        "in its owner module's system and keep it on a component or resource (AGENTS.md rule `write-owner`, the owner "
        "test in ARCHITECTURE 3.6):\n${EXTRACT_OWNER_TEXT}")
endif()

set(TEMP_PATH_ERRORS "")
foreach(FILE_PATH IN LISTS ALL_CODE_FILES)
    file(RELATIVE_PATH RELATIVE_FILE "${SOURCE_ROOT}" "${FILE_PATH}")
    if(NOT RELATIVE_FILE MATCHES "^tests/" OR RELATIVE_FILE STREQUAL "tests/support/TestTemporaryPath.h"
       OR RELATIVE_FILE STREQUAL "tests/core/TestCoreReflection.cpp")
        continue()
    endif()
    file(READ "${FILE_PATH}" FILE_TEXT)
    if(FILE_TEXT MATCHES "temp_directory_path[ \t]*\\(")
        list(APPEND TEMP_PATH_ERRORS "  - ${RELATIVE_FILE}")
    endif()
endforeach()
if(TEMP_PATH_ERRORS)
    string(JOIN "\n" TEMP_PATH_TEXT ${TEMP_PATH_ERRORS})
    message(FATAL_ERROR
        "Tests take temp paths only from plana::test::MakeUniqueTemporaryPath or ScopedTemporaryDirectory "
        "(tests/support/TestTemporaryPath.h), never std::filesystem::temp_directory_path() (AGENTS.md rule "
        "`tests-with-every-change`):\n${TEMP_PATH_TEXT}")
endif()

# docs/ARCHITECTURE.md shows the module graph twice: the 2.1 table lists each target's dependencies, and the section 2
# Mermaid diagram has a node for every module in the table (core is left out there by design). The table's dependency
# cells stay ASCII (CMake regex reads bytes).
set(ARCHITECTURE_DOC "${SOURCE_ROOT}/docs/ARCHITECTURE.md")
set(MODULE_DOC_ERRORS "")
set(DOCUMENTED_TARGETS "")
file(STRINGS "${ARCHITECTURE_DOC}" TABLE_ROWS REGEX "^\\| `plana::[a-z_]+` \\|")
foreach(ROW IN LISTS TABLE_ROWS)
    string(REGEX MATCH "^\\| `(plana::[a-z_]+)` \\|[^|]*\\|([^|]*)\\|" MATCHED_ROW "${ROW}")
    set(TARGET_NAME "${CMAKE_MATCH_1}")
    set(DEPENDENCY_CELL "${CMAKE_MATCH_2}")
    list(APPEND DOCUMENTED_TARGETS "${TARGET_NAME}")
    if(NOT TARGET_NAME IN_LIST PLANA_MODULE_TARGETS)
        list(APPEND MODULE_DOC_ERRORS "  - table row '${TARGET_NAME}' is not in cmake/ModuleDependencies.cmake")
        continue()
    endif()
    string(REGEX MATCHALL "`[a-z_]+`" DOCUMENTED "${DEPENDENCY_CELL}")
    list(TRANSFORM DOCUMENTED REPLACE "`([a-z_]+)`" "plana::\\1")
    plana_module_dependencies(LISTED "${TARGET_NAME}")
    list(SORT DOCUMENTED)
    list(SORT LISTED)
    if(NOT "${DOCUMENTED}" STREQUAL "${LISTED}")
        string(JOIN ", " DOCUMENTED ${DOCUMENTED})
        string(JOIN ", " LISTED ${LISTED})
        list(APPEND MODULE_DOC_ERRORS "  - table row '${TARGET_NAME}' has [${DOCUMENTED}], the list has [${LISTED}]")
    endif()
endforeach()
file(STRINGS "${ARCHITECTURE_DOC}" MERMAID_NODES REGEX "^[ \t]+[A-Za-z0-9_]+\\[\"[a-z0-9_]+\"\\]$")
list(TRANSFORM MERMAID_NODES REPLACE "^.*\\[\"([a-z0-9_]+)\"\\].*$" "\\1")
set(DOCUMENTED_MODULES ${DOCUMENTED_TARGETS})
list(TRANSFORM DOCUMENTED_MODULES REPLACE "^plana::|_lib$" "")
list(REMOVE_ITEM DOCUMENTED_MODULES core)
foreach(MODULE IN LISTS DOCUMENTED_MODULES)
    if(NOT MODULE IN_LIST MERMAID_NODES)
        list(APPEND MODULE_DOC_ERRORS "  - the diagram has no node [\"${MODULE}\"]")
    endif()
endforeach()
foreach(MODULE IN LISTS MERMAID_NODES)
    if(NOT MODULE IN_LIST DOCUMENTED_MODULES)
        list(APPEND MODULE_DOC_ERRORS "  - diagram node [\"${MODULE}\"] has no table row")
    endif()
endforeach()
foreach(TARGET_NAME IN LISTS PLANA_MODULE_TARGETS)
    string(REGEX REPLACE "^plana::|_lib$" "" FOLDER_NAME "${TARGET_NAME}")
    # A planned module (plana::net) has no folder and needs no row yet.
    if(NOT TARGET_NAME IN_LIST DOCUMENTED_TARGETS AND (EXISTS "${SOURCE_ROOT}/engine/${FOLDER_NAME}"
       OR EXISTS "${SOURCE_ROOT}/tools/${FOLDER_NAME}"))
        list(APPEND MODULE_DOC_ERRORS "  - the table has no row for '${TARGET_NAME}'")
    endif()
endforeach()
if(MODULE_DOC_ERRORS)
    string(JOIN "\n" MODULE_DOC_TEXT ${MODULE_DOC_ERRORS})
    message(FATAL_ERROR
        "docs/ARCHITECTURE.md section 2 and cmake/ModuleDependencies.cmake differ:\n${MODULE_DOC_TEXT}")
endif()
