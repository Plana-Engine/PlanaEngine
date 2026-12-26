add_compile_definitions(PLANA_LOG_CATEGORY=Net)
add_library(plana_net STATIC
    src/LoopbackTransport.cpp
    src/NetConnection.cpp
    src/NetConnections.cpp
    src/NetSession.cpp
    src/ReplicatedTypes.cpp
    src/ReplicationReceiver.cpp
    src/ReplicationSender.cpp
    src/TransformTrack.cpp
    src/UdpTransport.cpp
    src/WorldReplication.cpp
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
        plana::world
    PRIVATE
        plana::compiler_options
        plana::platform
)

if(WIN32)
    target_link_libraries(plana_net PRIVATE ws2_32)
endif()
