# Header-only magic_enum installed under include/plana/core/detail/magic_enum: `#include <magic_enum/...>` does not
# resolve anywhere, so engine, tools, games and tests reach it only through plana/core/EnumNames.h.
set(VCPKG_BUILD_TYPE release)

vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO Neargye/magic_enum
    REF "v${VERSION}"
    SHA512 ba20ecefd3bf01c44e0b321bdff55b1f39067d416e9c1afb0b3661289ce26b455ca8736baf4782c19c8f737c0763fa8eb3cf235527cc2f1dbf5b924a767a8ed7
    HEAD_REF master
)

set(header_dir "${CURRENT_PACKAGES_DIR}/include/plana/core/detail/magic_enum")
file(INSTALL "${SOURCE_PATH}/include/magic_enum/" DESTINATION "${header_dir}" FILES_MATCHING PATTERN "*.hpp")

file(GLOB_RECURSE headers "${header_dir}/*")
foreach(header IN LISTS headers)
    file(READ "${header}" text)
    string(REPLACE "#include <magic_enum/" "#include <plana/core/detail/magic_enum/" rewritten "${text}")
    if(NOT rewritten STREQUAL text)
        file(WRITE "${header}" "${rewritten}")
    endif()
endforeach()

# find_package(magic_enum) looks in share/magic_enum (the package name), not share/magic-enum (the port name).
file(INSTALL "${CMAKE_CURRENT_LIST_DIR}/magic_enumConfig.cmake" DESTINATION "${CURRENT_PACKAGES_DIR}/share/magic_enum")
file(INSTALL "${CMAKE_CURRENT_LIST_DIR}/usage" DESTINATION "${CURRENT_PACKAGES_DIR}/share/${PORT}")
vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
