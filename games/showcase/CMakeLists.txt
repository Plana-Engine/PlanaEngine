add_library(plana_showcase_lib STATIC
    src/ShowcaseModule.cpp
    src/QuitAction.cpp
    src/ViewCamera.cpp
    src/material_showcase/AgedUnits.cpp
    src/toon_showcase/ToonStage.cpp
    src/LevelVariants.cpp
    src/magic_showcase/FilmShots.cpp
    src/magic_showcase/SpellCast.cpp
    src/magic_showcase/TimedEffects.cpp
    src/ui_showcase/Bag.cpp
    src/ui_showcase/Schedule.cpp
    src/ui_showcase/Numbers.cpp
    src/ui_showcase/Report.cpp
    src/ui_showcase/Roster.cpp
    src/ui_showcase/RosterStage.cpp
    src/ui_showcase/Scan.cpp
    src/ui_showcase/SettingsForm.cpp
    src/ui_showcase/UiPages.cpp
    src/ui_showcase/Storage.cpp
    src/ui_showcase/Workbench.cpp
    src/weather_showcase/WeatherPicker.cpp
)
add_library(plana::games::showcase ALIAS plana_showcase_lib)

target_include_directories(plana_showcase_lib
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(plana_showcase_lib
    PUBLIC
        plana::gameplay
    PRIVATE
        plana::compiler_options
)

plana_add_game_project()
