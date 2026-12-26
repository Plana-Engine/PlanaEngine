add_compile_definitions(PLANA_LOG_CATEGORY=Cloth)
add_library(plana_cloth STATIC
    src/Cloth.cpp
)
add_library(plana::cloth ALIAS plana_cloth)
plana_optimize_in_debug(plana_cloth)

target_include_directories(plana_cloth
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(plana_cloth
    PUBLIC
        plana::core
        plana::asset
        plana::world
        plana::physics
        plana::anim
    PRIVATE
        plana::compiler_options
)
