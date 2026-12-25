add_compile_definitions(PLANA_LOG_CATEGORY=Net)
add_library(plana_net STATIC
    src/LoopbackTransport.cpp
    src/NetConnection.cpp
    src/NetConnections.cpp
    src/UdpTransport.cpp
)
add_library(plana::net ALIAS plana_net)
plana_optimize_in_debug(plana_net)

target_include_directories(plana_net
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(plana_net
    PUBLIC
        plana::core
    PRIVATE
        plana::compiler_options
        plana::platform
)

if(WIN32)
    target_link_libraries(plana_net PRIVATE ws2_32)
endif()
