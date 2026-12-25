add_compile_definitions(PLANA_LOG_CATEGORY=Audio)
find_path(PLANA_MINIAUDIO_INCLUDE_DIR NAMES miniaudio.h REQUIRED)

add_library(miniaudio_backend STATIC
    src/MiniaudioBackend.cpp
)
target_include_directories(miniaudio_backend
    PUBLIC
        "${PLANA_MINIAUDIO_INCLUDE_DIR}"
)
target_compile_features(miniaudio_backend PUBLIC cxx_std_23)
target_compile_definitions(miniaudio_backend
    PUBLIC
        MA_NO_RESOURCE_MANAGER
        MA_NO_ENCODING
        $<$<BOOL:${PLANA_HEADLESS_ONLY}>:MA_NO_DEVICE_IO>
)
set_target_properties(miniaudio_backend PROPERTIES CXX_CLANG_TIDY "")
if(MSVC)
    target_compile_options(miniaudio_backend PRIVATE /W0 /utf-8)
else()
    target_compile_options(miniaudio_backend PRIVATE -w)
    find_package(Threads REQUIRED)
    target_link_libraries(miniaudio_backend PUBLIC Threads::Threads ${CMAKE_DL_LIBS} m)
endif()

add_library(plana_audio STATIC
    src/AudioEngine.cpp
    src/HeadphoneFilters.cpp
    src/PaudioSource.cpp
    src/Reverb.cpp
    src/SoundCue.cpp
    src/SoundFile.cpp
    src/SoundSummary.cpp
    src/SpatialMix.cpp
    src/SpatialPanner.cpp
)
add_library(plana::audio ALIAS plana_audio)
plana_optimize_in_debug(plana_audio)

target_include_directories(plana_audio
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(plana_audio
    PUBLIC
        plana::core
        plana::platform
    PRIVATE
        plana::compiler_options
        plana::asset
        miniaudio_backend
        Opus::opus
)
