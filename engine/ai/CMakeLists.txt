add_compile_definitions(PLANA_LOG_CATEGORY=Ai)
add_library(plana_ai STATIC
    src/Behavior.cpp
    src/NavigationMesh.cpp
    src/Navigation.cpp
    src/Perception.cpp
)
add_library(plana::ai ALIAS plana_ai)
plana_optimize_in_debug(plana_ai)

target_include_directories(plana_ai
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(plana_ai
    PUBLIC
        plana::core
        plana::platform
        plana::world
    PRIVATE
        plana::compiler_options
        plana::physics
        RecastNavigation::Recast
        RecastNavigation::Detour
)
