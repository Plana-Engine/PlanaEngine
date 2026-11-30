add_library(plana_vehicle_sandbox_lib STATIC
    src/VehicleGameplayComponents.cpp
    src/VehicleSandboxModule.cpp
)
add_library(plana::samples::vehicle_sandbox ALIAS plana_vehicle_sandbox_lib)

target_include_directories(plana_vehicle_sandbox_lib
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(plana_vehicle_sandbox_lib
    PUBLIC
        plana::runtime
        plana::gameplay
    PRIVATE
        plana::compiler_options
)

# Game executable, generated main() and launcher/registry entry come from plana_project.json.
plana_add_game_project()
