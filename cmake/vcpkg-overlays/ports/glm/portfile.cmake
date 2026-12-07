# Header-only glm installed under include/plana/core/detail/glm: `#include <glm/...>` does not resolve anywhere, so
# engine, tools, games and tests reach glm only through plana/core/Math.h.
set(VCPKG_BUILD_TYPE release)

vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO g-truc/glm
    REF "${VERSION}"
    SHA512 0a490f0c79cd4a8ba54f37358f8917cef961dab9e61417c84ae0959c61bc860e5b83f4fb7f27169fb3d08eef1d84131bddde23d60876922310205c901b1273aa
    HEAD_REF master
)

set(header_dir "${CURRENT_PACKAGES_DIR}/include/plana/core/detail/glm")
file(INSTALL "${SOURCE_PATH}/glm/" DESTINATION "${header_dir}"
    FILES_MATCHING PATTERN "*.hpp" PATTERN "*.inl" PATTERN "*.h"
)

# glm includes itself with relative paths; rewrite any `<glm/...>` include so the moved headers never need the old root.
file(GLOB_RECURSE headers "${header_dir}/*")
foreach(header IN LISTS headers)
    file(READ "${header}" text)
    string(REPLACE "#include <glm/" "#include <plana/core/detail/glm/" rewritten "${text}")
    if(NOT rewritten STREQUAL text)
        file(WRITE "${header}" "${rewritten}")
    endif()
endforeach()

file(INSTALL "${CMAKE_CURRENT_LIST_DIR}/glmConfig.cmake" DESTINATION "${CURRENT_PACKAGES_DIR}/share/${PORT}")
file(INSTALL "${CMAKE_CURRENT_LIST_DIR}/usage" DESTINATION "${CURRENT_PACKAGES_DIR}/share/${PORT}")
vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/copying.txt")
