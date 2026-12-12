# Enforces PlanaEngine architecture rules that are not code style: public header isolation (AGENTS.md rule
# `header-isolation`), no Plana*/plana_* type prefixes (rule `names`), interface-only inheritance (rule
# `interface-only-inheritance`), no bare EntityId in components (rule `ecs-state-placement`), no
# engine timer/job/file/process/platform headers or engine log macros in games/* (rule `multiplayer-ready`), no Vulkan outside engine/rhi/src
# (rule `vulkan-in-rhi`), no nlohmann/json outside engine/core/src, log categories matching the module folder, plus
# exceptions (rule `exception-boundary`), the function-size ratchet, reflected field names, milestone labels in code and fixed temp paths in tests, and the feature-module headers render_extract includes.
# Runs as CTest `plana_architecture_check`, independent of PLANA_ENFORCE_STYLE.
# Usage: cmake -DSOURCE_ROOT=<repo> -P cmake/CheckArchitecture.cmake
cmake_minimum_required(VERSION 3.25)

if(NOT DEFINED SOURCE_ROOT)
    message(FATAL_ERROR "SOURCE_ROOT must be provided to CheckArchitecture.cmake")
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

# Enforce AGENTS.md rule `header-isolation`: never leak OS/SDK/third-party headers in public headers.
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
    "^[ \t]*#[ \t]*include[ \t]*[<\"](Windows\\.h|windows\\.h|WinSock2\\.h|winsock2\\.h|WS2tcpip\\.h|sys/socket\\.h|SDL3/|vulkan/|vk_mem_alloc\\.h|Volk/|volk\\.h|slang\\.h|slang-com-ptr\\.h|Jolt/|imgui\\.h|imgui_internal\\.h|imgui_impl_|fastgltf/|stb_image|lodepng\\.h|tracy/|miniaudio\\.h|opus\\.h|opus/)([^>\"]*)[>\"]"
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

        # string(REGEX REPLACE) re-applies `^` after each match, so cut at the first ':' with FIND instead.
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
        "Inheritance rule violation(s) detected (AGENTS.md rule `interface-only-inheritance`):\n${INHERITANCE_TEXT}")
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
    "^[ \t]*#[ \t]*include[ \t]*[<\"](plana/core/Timer\\.h|plana/core/JobSystem\\.h|plana/platform/FileSystem\\.h|plana/platform/FileWatcher\\.h|plana/platform/Process\\.h|plana/platform/Platform\\.h|plana/core/Log\\.h)[>\"]"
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

# Game C++ code names prefabs only through the generated plana/games/<game>/Prefabs.h (cmake/PlanaGameProject.cmake),
# where a misspelled or deleted prefab is a compile error; a path string or a hand-built PrefabPath would only fail when
# the game runs.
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

# Log category = the module the file lives in (ARCHITECTURE 3.1, Log): engine/<module> logs as that module's
# core::LogCategory, tools/<tool> as that tool's. games/* use PLANA_GAME_LOG_* (checked above). tests/* are not
# checked: they log as Test but also log other categories to test per-category levels.
# Catches a log call copied from another module together with its category.
set(LOG_CATEGORY_BY_FOLDER
    "engine/core:Core"
    "engine/platform:Platform"
    "engine/rhi:Rhi"
    "engine/render:Render"
    "engine/render_extract:Render"
    "engine/asset:Asset"
    "engine/audio:Audio"
    "engine/physics:Physics"
    "engine/anim:Animation"
    "engine/world:World"
    "engine/gameplay:Gameplay"
    "engine/runtime:Runtime"
    "engine/agent:Agent"
    "engine/launch:Launch"
    "tools/cli:Cli"
    "tools/cooker:Cooker"
    "tools/devtools:DevTools"
)
set(LOG_CATEGORY_ERRORS "")
foreach(LOG_PATH IN LISTS ALL_CODE_FILES)
    file(RELATIVE_PATH LOG_RELATIVE "${SOURCE_ROOT}" "${LOG_PATH}")
    # The macro definitions themselves take a parameter named Category.
    if(LOG_RELATIVE MATCHES "^engine/core/include/plana/core/Log\\.h$|^engine/gameplay/include/plana/gameplay/GameLog\\.h$")
        continue()
    endif()
    set(EXPECTED_CATEGORY "")
    foreach(LOG_ENTRY IN LISTS LOG_CATEGORY_BY_FOLDER)
        string(REPLACE ":" ";" LOG_PAIR "${LOG_ENTRY}")
        list(GET LOG_PAIR 0 LOG_FOLDER)
        list(GET LOG_PAIR 1 LOG_CATEGORY)
        if(LOG_RELATIVE MATCHES "^${LOG_FOLDER}/")
            set(EXPECTED_CATEGORY "${LOG_CATEGORY}")
        endif()
    endforeach()
    if(EXPECTED_CATEGORY STREQUAL "")
        continue()
    endif()
    file(READ "${LOG_PATH}" LOG_TEXT)
    string(REGEX MATCHALL "PLANA_LOG_(TRACE|DEBUG|INFO|WARN|ERROR|FATAL)\\([ \t\r\n]*[A-Za-z0-9_]+" LOG_CALLS "${LOG_TEXT}")
    foreach(LOG_CALL IN LISTS LOG_CALLS)
        string(REGEX REPLACE "^.*[( \t\r\n]([A-Za-z0-9_]+)$" "\\1" USED_CATEGORY "${LOG_CALL}")
        if(NOT USED_CATEGORY STREQUAL EXPECTED_CATEGORY)
            list(APPEND LOG_CATEGORY_ERRORS "  - ${LOG_RELATIVE}: ${USED_CATEGORY} (expected ${EXPECTED_CATEGORY})")
        endif()
    endforeach()
endforeach()
if(LOG_CATEGORY_ERRORS)
    list(REMOVE_DUPLICATES LOG_CATEGORY_ERRORS)
    string(JOIN "\n" LOG_CATEGORY_TEXT ${LOG_CATEGORY_ERRORS})
    message(FATAL_ERROR
        "Log calls use another module's category (ARCHITECTURE.md 3.1, Log: the category is the module the file "
        "lives in):\n${LOG_CATEGORY_TEXT}")
endif()

# Enforce AGENTS.md rule `ecs-state-placement` links: an ECS component (`struct <Name>Component`) never stores a bare
# world::EntityId, a slot number that goes stale on save, rewind, scene reload or slot reuse, in any form (a member, a
# container or optional of it, any namespace spelling). Use world::EntityRef (saves the Uuid, World::Resolve refreshes
# the cache). Every engine/games header and source is scanned. Transient query/event structs (RaycastHit, contact
# events) are not checked.
file(GLOB_RECURSE COMPONENT_HEADERS
    LIST_DIRECTORIES false
    "${SOURCE_ROOT}/engine/*.h"
    "${SOURCE_ROOT}/engine/*.cpp"
    "${SOURCE_ROOT}/games/*.h"
    "${SOURCE_ROOT}/games/*.cpp"
)
set(ENTITY_ID_MEMBER_ERRORS "")
foreach(HDR_PATH IN LISTS COMPONENT_HEADERS)
    file(STRINGS "${HDR_PATH}" HDR_LINES)
    set(CURRENT_COMPONENT "")
    foreach(HDR_LINE IN LISTS HDR_LINES)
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
# DevTools ImGui_ImplSDL3_InitForVulkan (input only), Slang [[vk::binding]]/[[vk::push_constant]] and the bindless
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
    # Re-read whole lines: file(STRINGS) results split at ';', which would cut a comment or string in two.
    file(READ "${FILE_PATH}" FILE_TEXT)
    string(REPLACE ";" "<semicolon>" FILE_TEXT "${FILE_TEXT}")
    string(REPLACE "\n" ";" FILE_LINES "${FILE_TEXT}")
    foreach(CANDIDATE_LINE IN LISTS FILE_LINES)
        string(REGEX REPLACE "\"([^\"\\\\]|\\\\.)*\"" "\"\"" CODE_ONLY "${CANDIDATE_LINE}")
        string(REGEX REPLACE "//.*$" "" CODE_ONLY "${CODE_ONLY}")
        if(CODE_ONLY MATCHES "${VULKAN_NAME_REGEX}")
            string(REPLACE "<semicolon>" ";" CANDIDATE_LINE "${CANDIDATE_LINE}")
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

# nlohmann/json is core's private JSON library: every other file uses core::Json (plana/core/Json.h) and
# core::ToCompactJsonText / ToCanonicalJsonText (plana/core/CanonicalJson.h).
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

# AGENTS.md rule `tick-rate-from-time`: the fixed tick rate is a setting, so engine, tools and games code never
# divides or multiplies by a literal 60 (1.0 / 60.0 as a step, DeltaSec * 60.0f as ticks). A system reads its step
# from world::FixedTime; a default outside a tick is core::DefaultFixedTickSec (plana/core/EngineRates.h); a rate that
# is 60 on purpose whatever the tick (a clip probe, a reference rate of tuning values) is a named `...Hz` constant.
# `//` comments are not checked. Tests are not checked: they pass steps to functions directly.
set(LITERAL_TICK_REGEX "[*/][ \t]*60(\\.0*)?f?([^0-9.xXA-Za-z_]|$)")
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
        "core::DefaultFixedTickSec outside a tick, or name a rate that is 60 on purpose (constexpr f32 ...Hz):\n"
        "${LITERAL_TICK_TEXT}")
endif()

# AGENTS.md rule `exception-boundary`: engine, tools and games code never throws, and `try` appears only in the files
# below, at most the given number of times. Each entry is a place where a call throws by design: a destructor calling
# a Shutdown() that may throw, a noexcept function guarding std::format / locking / logging, a loop that must survive
# one failing request, the crash handler reading the active exception, or a process entry point. Removing a `try` needs no
# edit here; a new one needs a new or raised entry with its reason. Tests are not checked.
set(EXCEPTION_TRY_ALLOWLIST
    # Destructors guarding Shutdown()/Stop()/Disconnect().
    "engine/agent/src/AgentIpcClient.cpp=1"
    "engine/core/src/JobSystem.cpp=2"  # + WakeMutex lock inside a noexcept worker step
    "engine/physics/src/PhysicsWorld.cpp=1"
    "engine/platform/src/Platform.cpp=1"
    "engine/render/src/GpuAssetCache.cpp=1"
    "engine/render/src/Renderer.cpp=1"
    "engine/rhi/src/Device.cpp=1"
    "engine/rhi/src/ShaderCompiler.cpp=1"
    "engine/runtime/src/Runtime.cpp=1"
    "tools/devtools/src/DevToolsApp.cpp=1"
    "engine/asset/src/AssetManager.cpp=2"  # + noexcept AssetLease::Reset
    "engine/agent/src/AgentIpcServer.cpp=2"  # + one RPC request failing must not stop the queue
    "engine/agent/src/AgentDispatcher.cpp=1"  # one tool call failing must not stop the dispatcher
    # noexcept logging and assert reporting (std::format, mutexes).
    "engine/core/include/plana/core/Assert.h=1"
    "engine/core/include/plana/core/Log.h=1"
    "engine/core/src/Assert.cpp=1"
    "engine/core/src/Log.cpp=1"
    # std::rethrow_exception to name an uncaught exception.
    "engine/platform/src/CrashHandler.cpp=1"
    # Process entry points.
    "engine/launch/src/Launch.cpp=1"
    "tools/cli/src/CliApp.cpp=1"
    "tools/cooker/src/Main.cpp=1"
)
set(EXCEPTION_ERRORS "")
foreach(FILE_PATH IN LISTS ALL_CODE_FILES)
    file(RELATIVE_PATH REL_PATH "${SOURCE_ROOT}" "${FILE_PATH}")
    if(REL_PATH MATCHES "^tests/")
        continue()
    endif()
    file(READ "${FILE_PATH}" CODE_TEXT)
    if(NOT CODE_TEXT MATCHES "(throw|try)")
        continue()
    endif()
    string(REGEX REPLACE "//[^\n]*" "" CODE_TEXT "${CODE_TEXT}")
    if(CODE_TEXT MATCHES "(^|[^A-Za-z0-9_])throw([^A-Za-z0-9_]|$)")
        list(APPEND EXCEPTION_ERRORS "  - ${REL_PATH}: `throw` (return core::Result, nullptr or std::optional)")
    endif()
    string(REGEX MATCHALL "(^|[^A-Za-z0-9_])try[ \t\n]*\{" TRY_MATCHES "${CODE_TEXT}")
    list(LENGTH TRY_MATCHES TRY_COUNT)
    if(TRY_COUNT EQUAL 0)
        continue()
    endif()
    set(TRY_ALLOWED 0)
    foreach(ALLOW_ENTRY IN LISTS EXCEPTION_TRY_ALLOWLIST)
        if(ALLOW_ENTRY MATCHES "^(.+)=([0-9]+)$" AND CMAKE_MATCH_1 STREQUAL REL_PATH)
            set(TRY_ALLOWED ${CMAKE_MATCH_2})
        endif()
    endforeach()
    if(TRY_COUNT GREATER TRY_ALLOWED)
        list(APPEND EXCEPTION_ERRORS "  - ${REL_PATH}: ${TRY_COUNT} `try` blocks, allowed ${TRY_ALLOWED}")
    endif()
endforeach()
if(EXCEPTION_ERRORS)
    string(JOIN "\n" EXCEPTION_TEXT ${EXCEPTION_ERRORS})
    message(FATAL_ERROR
        "Exceptions are used only where a call throws by design (AGENTS.md rule `exception-boundary`). Report failures "
        "as return values; wrap a throwing third-party or standard call in `try` only if it cannot be avoided, and then "
        "add the file to "
        "EXCEPTION_TRY_ALLOWLIST in cmake/CheckArchitecture.cmake with the reason:\n${EXCEPTION_TEXT}")
endif()

# AGENTS.md rule `exception-boundary`: a call that can fail for more than one reason returns core::Result<T>
# (plana/core/Result.h), never bool with a `std::string& OutError` out-parameter. Tests are not checked.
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

# AGENTS.md rule `function-size`: clang-tidy caps functions at 200 lines. Older functions carry a
# NOLINTNEXTLINE(readability-function-size) marker. The marker count may not go up: a new marker means a new
# long function, so split it instead. Removing a marker needs no edit here (pull requests run side by side, and
# each lowering the same number broke the others); lower the number now and then to the current count.
set(FUNCTION_SIZE_MARKER_MAX 36)
set(FUNCTION_SIZE_MARKER_COUNT 0)
set(FUNCTION_SIZE_MARKER_FILES "")
foreach(FILE_PATH IN LISTS ALL_CODE_FILES)
    file(STRINGS "${FILE_PATH}" MARKER_LINES REGEX "NOLINTNEXTLINE\\(readability-function-size\\)")
    list(LENGTH MARKER_LINES MARKER_LINE_COUNT)
    if(MARKER_LINE_COUNT GREATER 0)
        math(EXPR FUNCTION_SIZE_MARKER_COUNT "${FUNCTION_SIZE_MARKER_COUNT} + ${MARKER_LINE_COUNT}")
        list(APPEND FUNCTION_SIZE_MARKER_FILES "  - ${FILE_PATH}: ${MARKER_LINE_COUNT}")
    endif()
endforeach()
if(FUNCTION_SIZE_MARKER_COUNT GREATER FUNCTION_SIZE_MARKER_MAX)
    string(JOIN "\n" FUNCTION_SIZE_MARKER_TEXT ${FUNCTION_SIZE_MARKER_FILES})
    message(FATAL_ERROR
        "Found ${FUNCTION_SIZE_MARKER_COUNT} NOLINTNEXTLINE(readability-function-size) markers, the allowed maximum is "
        "${FUNCTION_SIZE_MARKER_MAX} (AGENTS.md rule `function-size`). Split the long function into named steps "
        "instead of adding a marker: move the code unchanged first, and put locals the steps share into a work struct "
        "(GltfCookJob):\n${FUNCTION_SIZE_MARKER_TEXT}")
endif()

# A bool return reports success or a fact the caller asked for, so ignoring it is a bug: every bool function declared
# in a header is [[nodiscard]]. A caller that really does not care writes `(void)Call(...)` with a comment saying why.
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

# AGENTS.md rule `json-keys-from-names`: a reflected field's JSON key is derived from its C++ name
# (core::JsonKeyFromCppName), so the name given to `.Field()`/`.EnumField()` must be the member it points at
# ("Outer.Inner" for a nested member). Write the name as a string literal right before the member pointer.
set(FIELD_NAME_ERRORS "")
set(FIELD_CALL_REGEX "\\.(Enum)?Field\\(")
set(FIELD_NAME_REGEX
    "\\.(Enum)?Field\\([ \t\r\n]*\"([^\"]*)\"[ \t\r\n]*,[ \t\r\n]*&[A-Za-z0-9_:]+::([A-Za-z0-9_]+)([ \t\r\n]*,[ \t\r\n]*&[A-Za-z0-9_:]+::([A-Za-z0-9_]+))?")
foreach(FILE_PATH IN LISTS ALL_CODE_FILES)
    file(READ "${FILE_PATH}" FILE_TEXT)
    string(REGEX MATCHALL "${FIELD_CALL_REGEX}" FIELD_CALLS "${FILE_TEXT}")
    if(NOT FIELD_CALLS)
        continue()
    endif()
    list(LENGTH FIELD_CALLS FIELD_CALL_COUNT)
    string(REGEX MATCHALL "${FIELD_NAME_REGEX}" FIELD_MATCHES "${FILE_TEXT}")
    list(LENGTH FIELD_MATCHES FIELD_MATCH_COUNT)
    if(NOT FIELD_MATCH_COUNT EQUAL FIELD_CALL_COUNT)
        list(APPEND FIELD_NAME_ERRORS
            "  - ${FILE_PATH}: ${FIELD_CALL_COUNT} .Field()/.EnumField() calls but only ${FIELD_MATCH_COUNT} start with "
            "a \"Name\" literal followed by a &Type::Member pointer")
    endif()
    foreach(FIELD_MATCH IN LISTS FIELD_MATCHES)
        string(REGEX MATCH "${FIELD_NAME_REGEX}" UNUSED "${FIELD_MATCH}")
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
        "Reflected field names must equal the member they point at, because the JSON key is derived from the name "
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
set(SIGN_FLIP_REGEX "(^|[^A-Za-z0-9_)\\]])-[A-Za-z_][A-Za-z0-9_>.-]*(\\.[xyz]|\\[[012]\\])([^A-Za-z0-9_]|$)")
foreach(FILE_PATH IN LISTS COOKER_CODE_FILES)
    if(FILE_PATH STREQUAL "${SOURCE_ROOT}/tools/cooker/include/plana/cooker/SourceConventions.h")
        continue()
    endif()
    file(STRINGS "${FILE_PATH}" COOKER_LINES)
    foreach(CANDIDATE_LINE IN LISTS COOKER_LINES)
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

# AGENTS.md rule `no-milestone-labels`: code, tests, scripts and their file names describe what the code does now,
# never which ROADMAP milestone or work item (M7, "M8 R2", "Legacy M1/M2", m8_stage_timeline, TestStageM8) added
# it. Research notes name the feature, never a milestone number. Milestones get renumbered, so those labels go stale
# and send an agent to history instead of the code.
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
# 1. A milestone label after a comment start, a string quote or a Markdown heading. Shader locals such as
#    `float3 M1` and unit suffixes such as `VolumeM3` are code, not labels, so plain code is not scanned for this one.
set(MILESTONE_LABEL_REGEX "(//|#|\")[^\n]*(^|[^A-Za-z0-9_])M[0-9][0-9]?([^A-Za-z0-9_]|$)")
# 2. A label inside a name anywhere: m8_stage, plana-m5-ik, _plana_m8_vmd, MakeM5SceneConfig, a Catch2 tag [m8].
set(MILESTONE_NAME_REGEX "(^|[^A-Za-z0-9])m[0-9][0-9]?[_-][A-Za-z]|[a-z]M[0-9][0-9]?[A-Z_]|\\[m[0-9][0-9]?\\]")
# 3. Research notes are prose, so any milestone number in them is a label.
set(MILESTONE_PROSE_REGEX "(^|[^A-Za-z0-9_])M[0-9][0-9]?([^A-Za-z0-9_]|$)")
set(MILESTONE_LABEL_ERRORS "")
foreach(FILE_PATH IN LISTS MILESTONE_SCAN_FILES)
    # The scene migrator and its test hold the old names they rewrite.
    if(FILE_PATH MATCHES "/(cmake/CheckArchitecture\\.cmake|scripts/migrate_scenes\\.py|tests/scripts/test_migrate_scenes\\.py)$")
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
        "unbuilt work; a renamed scene asset or field also needs a step in scripts/migrate_scenes.py):\n${MILESTONE_LABEL_TEXT}")
endif()

# AGENTS.md rule `names`: a type's suffix says what kind of data it is (Config = what a system is created
# with, Params = tuning profile values, Settings = per-frame values the renderer or debug draw reads, Description =
# creation or binary record description, Options = inputs of one call or command line, State = mutable runtime
# state, Info = read-only query result, Request = one-shot command sent with World::SendRequest, Message = event
# written with World::WriteMessage, Resource = game resource). Synonyms of these suffixes are not used, and only
# components, tuning Params, requests, messages and game resources are reflected.
set(TYPE_SUFFIX_ERRORS "")
set(TYPE_SUFFIX_SYNONYM_REGEX
    "(struct|class)[ \t]+[A-Z][A-Za-z0-9]*(Parameters|Param|Configuration|Cfg|Setting|Prefs|Opts|Option|Props)[ \t\r\n{:;]")
set(REFLECTED_TYPE_REGEX "TypeBuilder<([A-Za-z0-9_:]+)>")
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
    string(REGEX MATCHALL "${REFLECTED_TYPE_REGEX}" REFLECTED_MATCHES "${FILE_TEXT}")
    foreach(REFLECTED_MATCH IN LISTS REFLECTED_MATCHES)
        string(REGEX MATCH "${REFLECTED_TYPE_REGEX}" UNUSED "${REFLECTED_MATCH}")
        set(REFLECTED_TYPE "${CMAKE_MATCH_1}")
        # `Self` is the alias the profiled look tuning types (ToonTuningParams, ...) use for themselves.
        if(NOT REFLECTED_TYPE MATCHES "(Component|Params|Request|Message|Resource)$"
           AND NOT REFLECTED_TYPE STREQUAL "Self"
           AND NOT RELATIVE_FILE MATCHES "^engine/core/")
            list(APPEND TYPE_SUFFIX_ERRORS
                "  - ${FILE_PATH}: reflects ${REFLECTED_TYPE}; only *Component, tuning *Params, *Request, *Message and game *Resource types are reflected")
        endif()
    endforeach()
endforeach()
if(TYPE_SUFFIX_ERRORS)
    string(JOIN "\n" TYPE_SUFFIX_TEXT ${TYPE_SUFFIX_ERRORS})
    message(FATAL_ERROR "Type suffixes have fixed meanings (AGENTS.md rule `names`):\n${TYPE_SUFFIX_TEXT}")
endif()

# AGENTS.md rule `write-owner`: a *WriteKey type is defined (with a body) only in its module's src/ folder, so no other
# code can make one. The compiler and World::RegisterComponent check the rest (which components own a WriteKey, and the
# `using RuntimeOf` pair).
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

# AGENTS.md rule `write-owner`, the owner test (ARCHITECTURE 3.5): render_extract copies what the owner modules
# computed into the RenderScene and computes nothing others also need. From the feature modules it includes only their
# data headers (*Component.h, *Components.h), so their systems, services and helpers (a physics raycast, a camera rig
# sweep, a debug line emitter) cannot be called from it; a value it needs is computed by its owner and kept on a
# component or resource. The one service it reads is ParticleSimulation: particles are visual only, and the service
# holds the instances drawn this frame (plana/particles/ParticleSimulation.h).
set(EXTRACT_OWNER_ERRORS "")
foreach(FILE_PATH IN LISTS ALL_CODE_FILES)
    file(RELATIVE_PATH RELATIVE_FILE "${SOURCE_ROOT}" "${FILE_PATH}")
    if(NOT RELATIVE_FILE MATCHES "^engine/render_extract/")
        continue()
    endif()
    file(STRINGS "${FILE_PATH}" INCLUDE_LINES REGEX "^#include \"plana/(anim|physics|particles|gameplay|audio|ui|ai)/")
    foreach(INCLUDE_LINE IN LISTS INCLUDE_LINES)
        string(REGEX REPLACE "^#include \"([^\"]+)\".*$" "\\1" INCLUDED "${INCLUDE_LINE}")
        if(NOT INCLUDED MATCHES "Components?\\.h$" AND NOT INCLUDED STREQUAL "plana/particles/ParticleSimulation.h")
            list(APPEND EXTRACT_OWNER_ERRORS "  - ${RELATIVE_FILE}: includes ${INCLUDED}")
        endif()
    endforeach()
endforeach()
if(EXTRACT_OWNER_ERRORS)
    string(JOIN "\n" EXTRACT_OWNER_TEXT ${EXTRACT_OWNER_ERRORS})
    message(FATAL_ERROR
        "render_extract reads only the feature modules' data headers (*Component.h, *Components.h); compute the value "
        "in its owner module's system and keep it on a component or resource (AGENTS.md rule `write-owner`, the owner "
        "test in ARCHITECTURE 3.5):\n${EXTRACT_OWNER_TEXT}")
endif()

# AGENTS.md rule `tests-with-every-change`: tests make temp files and folders only through tests/support
# TestTemporaryPath.h (MakeUniqueTemporaryPath, ScopedTemporaryDirectory), so plana_tests running at once in several
# worktrees never write or delete each other's files. A fixed `temp_directory_path() / "name"` path made the Shader Hot
# Reload test fail when two worktrees ran it together. TestCoreReflection.cpp checks the helper's folder.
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
