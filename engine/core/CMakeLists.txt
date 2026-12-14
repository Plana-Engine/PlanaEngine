add_library(plana_core STATIC
    src/AssetPath.cpp
    src/Assert.cpp
    src/BuildInfo.cpp
    src/CanonicalJson.cpp
    src/FramePacer.cpp
    src/GameTimer.cpp
    src/GroundMotion.cpp
    src/Json.cpp
    src/JsonObjectReader.cpp
    src/JobSystem.cpp
    src/Log.cpp
    src/LogHistory.cpp
    src/Profiler.cpp
    src/Reflection.cpp
    src/SchemaUpgrade.cpp
    src/StringId.cpp
    src/Timer.cpp
    src/UiDrawList.cpp
    src/Uuid.cpp
)
add_library(plana::core ALIAS plana_core)
plana_optimize_in_debug(plana_core)

target_include_directories(plana_core
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(plana_core
    PUBLIC
        plana::compiler_options
        glm::glm
        magic_enum::magic_enum
    PRIVATE
        # Hidden behind core::Json (Json.cpp parses, CanonicalJson.cpp formats numbers and strings).
        nlohmann_json::nlohmann_json
)

if(PLANA_ENABLE_TRACY)
    target_link_libraries(plana_core
        PRIVATE
            Tracy::TracyClient
    )
endif()

# Build commit for core::GetBuildInfo (cmake/WriteBuildCommit.cmake): written now and refreshed before every build.
set(PLANA_BUILD_COMMIT_HEADER "${CMAKE_CURRENT_BINARY_DIR}/generated/BuildCommitGenerated.h")
execute_process(
    COMMAND "${CMAKE_COMMAND}"
        "-DPLANA_REPO_DIR=${PROJECT_SOURCE_DIR}"
        "-DPLANA_OUTPUT_FILE=${PLANA_BUILD_COMMIT_HEADER}"
        -P "${PROJECT_SOURCE_DIR}/cmake/WriteBuildCommit.cmake"
)
add_custom_target(plana_build_commit
    COMMAND "${CMAKE_COMMAND}"
        "-DPLANA_REPO_DIR=${PROJECT_SOURCE_DIR}"
        "-DPLANA_OUTPUT_FILE=${PLANA_BUILD_COMMIT_HEADER}"
        -P "${PROJECT_SOURCE_DIR}/cmake/WriteBuildCommit.cmake"
    BYPRODUCTS "${PLANA_BUILD_COMMIT_HEADER}"
    COMMENT "Refreshing build commit"
    VERBATIM
)
add_dependencies(plana_core plana_build_commit)
target_include_directories(plana_core PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_compile_definitions(plana_core PRIVATE "PLANA_BUILD_CONFIG=\"$<CONFIG>\"")
