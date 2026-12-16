add_compile_definitions(PLANA_LOG_CATEGORY=Video)
# dav1d (AV1 decoder, BSD-2-Clause) ships pkg-config files only; find it directly so Windows builds need no pkg-config.
find_path(PLANA_DAV1D_INCLUDE_DIR NAMES dav1d/dav1d.h REQUIRED)
find_library(PLANA_DAV1D_LIBRARY NAMES dav1d libdav1d REQUIRED)
add_library(Dav1d::Dav1d UNKNOWN IMPORTED)
set_target_properties(Dav1d::Dav1d PROPERTIES
    IMPORTED_LOCATION "${PLANA_DAV1D_LIBRARY}"
    INTERFACE_INCLUDE_DIRECTORIES "${PLANA_DAV1D_INCLUDE_DIR}"
)
if(NOT WIN32)
    find_package(Threads REQUIRED)
    set_target_properties(Dav1d::Dav1d PROPERTIES INTERFACE_LINK_LIBRARIES "Threads::Threads;${CMAKE_DL_LIBS}")
endif()

add_library(plana_video STATIC
    src/VideoClip.cpp
    src/VideoDecoder.cpp
)
add_library(plana::video ALIAS plana_video)
plana_optimize_in_debug(plana_video)

target_include_directories(plana_video
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(plana_video
    PUBLIC
        plana::core
        plana::asset
    PRIVATE
        plana::compiler_options
        Dav1d::Dav1d
)
