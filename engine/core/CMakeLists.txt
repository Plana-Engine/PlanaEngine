add_library(plana_core STATIC
    src/Assert.cpp
    src/CanonicalJson.cpp
    src/JobSystem.cpp
    src/Log.cpp
    src/Memory.cpp
    src/Profiler.cpp
    src/Reflection.cpp
    src/Timer.cpp
    src/Uuid.cpp
)
add_library(plana::core ALIAS plana_core)

target_include_directories(plana_core
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(plana_core
    PUBLIC
        plana::compiler_options
        glm::glm
        nlohmann_json::nlohmann_json
)

if(PLANA_ENABLE_TRACY)
    target_link_libraries(plana_core
        PRIVATE
            Tracy::TracyClient
    )
endif()
