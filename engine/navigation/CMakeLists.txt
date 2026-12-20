add_compile_definitions(PLANA_LOG_CATEGORY=Navigation)
add_library(plana_navigation STATIC
    src/NavigationMesh.cpp
    src/Navigation.cpp
)
add_library(plana::navigation ALIAS plana_navigation)
plana_optimize_in_debug(plana_navigation)

target_include_directories(plana_navigation
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(plana_navigation
    PUBLIC
        plana::core
        plana::world
    PRIVATE
        plana::compiler_options
        plana::physics
        RecastNavigation::Recast
        RecastNavigation::Detour
        RecastNavigation::DetourTileCache
)
