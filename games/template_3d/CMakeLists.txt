add_library(plana_template_3d_lib STATIC
    src/Template3dModule.cpp
)
add_library(plana::games::template_3d ALIAS plana_template_3d_lib)

target_include_directories(plana_template_3d_lib
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(plana_template_3d_lib
    PUBLIC
        plana::gameplay
    PRIVATE
        plana::compiler_options
)

plana_add_game_project()
