add_compile_definitions(PLANA_LOG_CATEGORY=Weather)
add_library(plana_weather STATIC
    src/Weather.cpp
    src/WeatherComponents.cpp
)
add_library(plana::weather ALIAS plana_weather)
plana_optimize_in_debug(plana_weather)

target_include_directories(plana_weather
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(plana_weather
    PUBLIC
        plana::core
        plana::world
    PRIVATE
        plana::compiler_options
)
