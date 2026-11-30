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

add_executable(plana_vehicle_sandbox
    src/Main.cpp
)

target_link_libraries(plana_vehicle_sandbox
    PRIVATE
        plana::compiler_options
        plana_vehicle_sandbox_lib
        plana::cli_lib
)
