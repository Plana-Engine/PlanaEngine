add_compile_definitions(PLANA_LOG_CATEGORY=Water)
add_library(plana_water STATIC
    src/SeaWaves.cpp
    src/ShoreWaves.cpp
    src/Water.cpp
    src/WaterContacts.cpp
    src/WaterSpray.cpp
)
add_library(plana::water ALIAS plana_water)
plana_optimize_in_debug(plana_water)

target_include_directories(plana_water
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(plana_water
    PUBLIC
        plana::core
        plana::asset
        plana::world
    PRIVATE
        plana::compiler_options
        plana::platform
        plana::physics
)
