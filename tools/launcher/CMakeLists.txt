add_compile_definitions(PLANA_LOG_CATEGORY=Launcher)

# Everything but the window: also built without one, so the tests run wherever the engine tests do.
add_library(plana_launcher_lib STATIC
    src/Installation.cpp
    src/LauncherSession.cpp
    src/ReleaseManifest.cpp
    src/Sha256.cpp
)
add_library(plana::launcher_lib ALIAS plana_launcher_lib)

target_include_directories(plana_launcher_lib
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(plana_launcher_lib
    PUBLIC
        plana::core
    PRIVATE
        plana::platform
)

if(NOT PLANA_BUILD_LAUNCHER)
    return()
endif()

# One program: run outside an installation it installs the engine and itself, inside one it is the launcher. Releases
# ship the windows-launcher preset's build, which links every library statically, so the installer is a single file.
find_package(unofficial-webview2 CONFIG REQUIRED)

add_executable(plana_launcher WIN32
    src/windows/DesktopIntegration.cpp
    src/windows/GitHubReleaseSource.cpp
    src/windows/LauncherWindow.cpp
    src/windows/Main.cpp
)
plana_add_windows_exe_resources(plana_launcher)

# The page, its pictures and its fonts, as RCDATA resources named after their files (LauncherWindow.cpp serves them).
# The names stand without quotes: rc.exe would make the quotes a part of the name.
file(GLOB _plana_launcher_page CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/ui/*" "${CMAKE_CURRENT_SOURCE_DIR}/fonts/*.woff2")
set(_plana_launcher_resources "")
foreach(_plana_launcher_file IN LISTS _plana_launcher_page)
    get_filename_component(_plana_launcher_name "${_plana_launcher_file}" NAME)
    string(APPEND _plana_launcher_resources "${_plana_launcher_name} RCDATA \"${_plana_launcher_file}\"\n")
endforeach()
set(_plana_launcher_rc "${CMAKE_CURRENT_BINARY_DIR}/launcher_page.rc")
file(CONFIGURE OUTPUT "${_plana_launcher_rc}" CONTENT "${_plana_launcher_resources}" @ONLY)
set_source_files_properties("${_plana_launcher_rc}" PROPERTIES OBJECT_DEPENDS "${_plana_launcher_page}")
target_sources(plana_launcher PRIVATE "${_plana_launcher_rc}")

target_compile_definitions(plana_launcher PRIVATE UNICODE)
target_link_libraries(plana_launcher
    PRIVATE
        plana::compiler_options
        plana::launcher_lib
        plana::platform
        plana::rhi
        unofficial::webview2::webview2
        advapi32
        dwmapi
        dxgi
        ole32
        shell32
        shlwapi
        winhttp
)
