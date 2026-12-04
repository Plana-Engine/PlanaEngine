add_library(plana_third_person_sample_lib STATIC
    src/ThirdPersonSampleModule.cpp
)
add_library(plana::games::third_person_sample ALIAS plana_third_person_sample_lib)

target_include_directories(plana_third_person_sample_lib
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(plana_third_person_sample_lib
    PUBLIC
        plana::runtime
        plana::gameplay
    PRIVATE
        plana::compiler_options
)

# Game executable, generated main() and launcher/registry entry come from plana_project.json.
plana_add_game_project()
