add_library(plana_platform STATIC
    src/FileSystem.cpp
    src/FileUtility.cpp
    src/FileWatcher.cpp
    src/InputActionMap.cpp
    src/PakFile.cpp
    src/Platform.cpp
    src/ChildProcess.cpp
    src/CrashHandler.cpp
    src/Process.cpp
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
    # CommandLineToArgvW (GetCurrentProcessArguments); symbols, callstacks and minidumps (CrashHandler).
    target_link_libraries(plana_platform
        PRIVATE
            shell32
            dbghelp
    )
endif()
