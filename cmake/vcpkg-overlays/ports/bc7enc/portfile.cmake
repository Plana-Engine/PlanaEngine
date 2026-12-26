vcpkg_check_linkage(ONLY_STATIC_LIBRARY)

vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO richgel999/bc7enc_rdo
    REF b9438627eef73a1157e84201b6fa6eb2ffd6d9f0
    SHA512 ddb91ebcc2899fc81efdb53883c117653ffb4055049e4e7c41ee2c41635f70c5aa95e5c36e2dede7d8a541f5d9cbb06dc83fa116a5f04b0cf14b3beebfcb3f70
    HEAD_REF master
)

# Only the block encoder and decoder: the repository builds a command line tool of it and more.
file(COPY "${CMAKE_CURRENT_LIST_DIR}/CMakeLists.txt" DESTINATION "${SOURCE_PATH}")

# Unoptimized, the encoders make a Debug cook of a textured model take about twice as long.
if(VCPKG_TARGET_IS_WINDOWS)
    if(VCPKG_CRT_LINKAGE STREQUAL "static")
        set(debug_flags "/MTd /Z7 /O2 /Ob2")
    else()
        set(debug_flags "/MDd /Z7 /O2 /Ob2")
    endif()
else()
    set(debug_flags "-g -O2")
endif()

vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS_DEBUG
        "-DCMAKE_CXX_FLAGS_DEBUG=${debug_flags}"
)
vcpkg_cmake_install()
vcpkg_cmake_config_fixup(PACKAGE_NAME bc7enc CONFIG_PATH share/bc7enc)
file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include")
vcpkg_copy_pdbs()

file(INSTALL "${CMAKE_CURRENT_LIST_DIR}/usage" DESTINATION "${CURRENT_PACKAGES_DIR}/share/${PORT}")
vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
