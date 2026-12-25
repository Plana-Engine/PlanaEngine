vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO jrouwe/JoltPhysics
    REF "v${VERSION}"
    SHA512 bacc3bba8b91f63c5e18c2fb1eb9e56b3d301214cf465c30ceca8995aeb016a24e8fcfc9d3f52f6458e03727707b14438b40127acb348b22b3ebd780623ec5f2
    HEAD_REF master
)

string(COMPARE EQUAL "${VCPKG_CRT_LINKAGE}" "static" USE_STATIC_CRT)

vcpkg_check_features(OUT_FEATURE_OPTIONS FEATURE_OPTIONS
    FEATURES
        debugrenderer       DEBUG_RENDERER_IN_DEBUG_AND_RELEASE
        profiler            PROFILER_IN_DEBUG_AND_RELEASE
        rtti                CPP_RTTI_ENABLED
)

vcpkg_cmake_get_vars(cmake_vars_file)
include("${cmake_vars_file}")

# Debug keeps Jolt's asserts (JPH_DEBUG) but is optimized: the engine's Debug build simulates on this library, and
# unoptimized it takes ~7 ms per tick for 1000 moving boxes.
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
    SOURCE_PATH "${SOURCE_PATH}/Build"
    OPTIONS
        -DTARGET_UNIT_TESTS=OFF
        -DTARGET_HELLO_WORLD=OFF
        -DTARGET_PERFORMANCE_TEST=OFF
        -DTARGET_SAMPLES=OFF
        -DTARGET_VIEWER=OFF
        -DDOUBLE_PRECISION=ON
        -DCROSS_PLATFORM_DETERMINISTIC=ON
        -DINTERPROCEDURAL_OPTIMIZATION=OFF
        -DUSE_STATIC_MSVC_RUNTIME_LIBRARY=${USE_STATIC_CRT}
        -DENABLE_ALL_WARNINGS=OFF
        -DOVERRIDE_CXX_FLAGS=OFF
        -DJPH_USE_DX12=OFF
        -DJPH_USE_VK=OFF
        -DJPH_USE_MTL=OFF
        -DJPH_USE_CPU_COMPUTE=ON
        -DENABLE_OBJECT_STREAM=ON
        -DFLOATING_POINT_EXCEPTIONS_ENABLED=OFF
        ${FEATURE_OPTIONS}
    OPTIONS_DEBUG
        "-DCMAKE_CXX_FLAGS_DEBUG=${debug_flags}"
    OPTIONS_RELEASE
        -DGENERATE_DEBUG_SYMBOLS=OFF
)

vcpkg_cmake_install()
vcpkg_copy_pdbs()
vcpkg_fixup_pkgconfig()

file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include")
vcpkg_cmake_config_fixup(PACKAGE_NAME Jolt CONFIG_PATH "lib/cmake/Jolt")

set(direct_definitions JPH_USE_CPU_COMPUTE JPH_OBJECT_STREAM JPH_DOUBLE_PRECISION JPH_CROSS_PLATFORM_DETERMINISTIC)
if(VCPKG_LIBRARY_LINKAGE STREQUAL "dynamic")
    list(APPEND direct_definitions JPH_SHARED_LIBRARY)
endif()
if("debugrenderer" IN_LIST FEATURES)
    list(APPEND direct_definitions JPH_DEBUG_RENDERER)
endif()
if("profiler" IN_LIST FEATURES)
    list(APPEND direct_definitions JPH_PROFILE_ENABLED)
endif()

set(core_preamble "#pragma once\n")
foreach(definition IN LISTS direct_definitions)
    string(APPEND core_preamble "\n#ifndef ${definition}\n#define ${definition}\n#endif")
endforeach()
vcpkg_replace_string("${CURRENT_PACKAGES_DIR}/include/Jolt/Core/Core.h" "#pragma once" "${core_preamble}")

file(INSTALL "${CMAKE_CURRENT_LIST_DIR}/usage" DESTINATION "${CURRENT_PACKAGES_DIR}/share/${PORT}")
vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
