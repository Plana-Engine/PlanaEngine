add_compile_definitions(PLANA_LOG_CATEGORY=Core)
add_library(plana_core STATIC
    src/AssetPath.cpp
    src/Assert.cpp
    src/BinaryCodec.cpp
    src/BitStream.cpp
    src/CanonicalJson.cpp
    src/ClosestName.cpp
    src/FieldCodec.cpp
    src/FramePacer.cpp
    src/GameTimer.cpp
    src/GroundMotion.cpp
    src/Json.cpp
    src/JsonObjectReader.cpp
    src/JobPool.cpp
    src/Log.cpp
    src/LogHistory.cpp
    src/Profiler.cpp
    src/Reflection.cpp
    src/SchemaUpgrade.cpp
    src/StringId.cpp
    src/Thread.cpp
    src/Timer.cpp
    src/UiControlValue.cpp
    src/UiDrawList.cpp
    src/UnknownName.cpp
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
        nlohmann_json::nlohmann_json
)

if(PLANA_ENABLE_TRACY)
    target_link_libraries(plana_core
        PRIVATE
            Tracy::TracyClient
    )
endif()

add_dependencies(plana_core plana_build_start)
