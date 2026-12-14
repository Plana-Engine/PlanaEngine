add_library(plana_horror_sample_lib STATIC
    src/Chaser.cpp
    src/Doors.cpp
    src/Drawers.cpp
    src/Flow.cpp
    src/Hiding.cpp
    src/HorrorSampleModule.cpp
    src/Keys.cpp
    src/Memos.cpp
    src/Messages.cpp
    src/Noises.cpp
    src/Players.cpp
)
add_library(plana::games::horror_sample ALIAS plana_horror_sample_lib)

target_include_directories(plana_horror_sample_lib
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(plana_horror_sample_lib
    PUBLIC
        plana::gameplay
    PRIVATE
        plana::compiler_options
)

# Game executable, generated main() and launcher/registry entry come from plana_project.json.
plana_add_game_project()
