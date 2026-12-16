add_compile_definitions(PLANA_LOG_CATEGORY=Character)
add_library(plana_character STATIC
    src/CharacterSystems.cpp
    src/LocomotionDebugDraw.cpp
)
add_library(plana::character ALIAS plana_character)
plana_optimize_in_debug(plana_character)

target_include_directories(plana_character
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(plana_character
    PUBLIC
        plana::core
        plana::world
    PRIVATE
        plana::compiler_options
        plana::platform
        plana::asset
        plana::physics
        plana::anim
)
