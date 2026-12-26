add_compile_definitions(PLANA_LOG_CATEGORY=Platform)
add_library(plana_platform STATIC
    src/Archive.cpp
    src/FileSystem.cpp
    src/FileUtility.cpp
    src/FileWatcher.cpp
    src/FolderWatcher.cpp
    src/GamepadSeats.cpp
    src/HttpDownload.cpp
    src/InputActionMap.cpp
    src/InputFrame.cpp
    src/InputPrompt.cpp
    src/PakFile.cpp
    src/Platform.cpp
    src/BuildInfo.cpp
    src/ChildProcess.cpp
    src/CrashHandler.cpp
    src/Process.cpp
    src/Sha256.cpp
    src/SharedLibrary.cpp
)
add_library(plana::platform ALIAS plana_platform)

target_include_directories(plana_platform
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(plana_platform
    PUBLIC
        plana::core
)

if(NOT PLANA_HEADLESS_ONLY)
    target_link_libraries(plana_platform
        PRIVATE
            SDL3::SDL3
    )
endif()

if(WIN32)
    target_link_libraries(plana_platform
        PRIVATE
            shell32
            dbghelp
            winhttp
            wtsapi32
    )
endif()

target_compile_definitions(plana_platform PRIVATE "PLANA_BUILD_CONFIG=\"$<CONFIG>\"")
