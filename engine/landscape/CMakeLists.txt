add_compile_definitions(PLANA_LOG_CATEGORY=World)
add_library(plana_landscape STATIC
    src/LandscapeComponents.cpp
)
add_library(plana::landscape ALIAS plana_landscape)
plana_optimize_in_debug(plana_landscape)

target_include_directories(plana_landscape
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(plana_landscape
    PUBLIC
        plana::core
        plana::world
    PRIVATE
        plana::physics
        plana::compiler_options
)
