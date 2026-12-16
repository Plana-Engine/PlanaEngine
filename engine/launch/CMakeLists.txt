add_compile_definitions(PLANA_LOG_CATEGORY=Launch)
add_library(plana_launch STATIC
    src/Launch.cpp
    src/LaunchOptions.cpp
)
add_library(plana::launch ALIAS plana_launch)

target_include_directories(plana_launch
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(plana_launch
    PUBLIC
        plana::core
        plana::runtime
    PRIVATE
        plana::compiler_options
)
