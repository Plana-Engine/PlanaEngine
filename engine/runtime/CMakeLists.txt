add_compile_definitions(PLANA_LOG_CATEGORY=Runtime)
add_library(plana_runtime STATIC
    src/Runtime.cpp
    src/RuntimeCapture.cpp
    src/RuntimeFrame.cpp
    src/RuntimeInspect.cpp
)
add_library(plana::runtime ALIAS plana_runtime)
plana_optimize_in_debug(plana_runtime)

target_include_directories(plana_runtime
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(plana_runtime
    PUBLIC
        plana::core
        plana::platform
        plana::audio
        plana::render
        plana::render_extract
        plana::world
    PRIVATE
        plana::rhi
        plana::asset
        plana::physics
        plana::anim
        plana::cloth
        plana::particles
        plana::ui
        plana::gameplay
        plana::navigation
        plana::ai
        plana::water
        plana::landscape
        plana::weather
        plana::net
)
