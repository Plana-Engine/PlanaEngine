add_library(plana_cooker_lib STATIC
    src/CookerApp.cpp
    src/GltfCooker.cpp
    src/HumanoidAutoMapper.cpp
    src/SpringBoneCooker.cpp
    src/TextureCooker.cpp
)
add_library(plana::cooker_lib ALIAS plana_cooker_lib)

target_include_directories(plana_cooker_lib
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE
        "${Stb_INCLUDE_DIR}"
)

target_link_libraries(plana_cooker_lib
    PUBLIC
        plana::asset
        plana::platform
        plana::core
    PRIVATE
        fastgltf::fastgltf
        meshoptimizer::meshoptimizer
)

add_executable(plana_cooker
    src/Main.cpp
)

set_target_properties(plana_cooker PROPERTIES
    OUTPUT_NAME "plana_cooker"
)

target_link_libraries(plana_cooker
    PRIVATE
        plana::cooker_lib
)

set(_plana_default_gltf "${CMAKE_SOURCE_DIR}/content/models/pbr_test_kit/pbr_test_kit.gltf")
set(_plana_mannequin_gltf "${CMAKE_SOURCE_DIR}/content/models/character_mannequin/character_mannequin.gltf")
set(_plana_mpfb2_human_glb "${CMAKE_SOURCE_DIR}/content/models/mpfb2_human/mpfb2_human.glb")
set(_plana_vroid_sample_vrm "${CMAKE_SOURCE_DIR}/content/models/vroid_sample_a/vroid_sample_a.vrm")
set(_plana_toon_kit_gltf "${CMAKE_SOURCE_DIR}/content/models/toon_test_kit/toon_test_kit.gltf")
set(_plana_cooked_dir "${CMAKE_SOURCE_DIR}/content/cooked")
set(_plana_cooked_manifest "${_plana_cooked_dir}/asset_manifest.json")

if(EXISTS "${_plana_default_gltf}")
    file(GLOB _plana_default_gltf_deps
        "${CMAKE_SOURCE_DIR}/content/models/pbr_test_kit/*"
        "${CMAKE_SOURCE_DIR}/content/models/character_mannequin/*"
        "${CMAKE_SOURCE_DIR}/content/models/mpfb2_human/*"
        "${CMAKE_SOURCE_DIR}/content/models/vroid_sample_a/*"
        "${CMAKE_SOURCE_DIR}/content/models/toon_test_kit/*"
    )
    add_custom_command(
        OUTPUT "${_plana_cooked_manifest}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${_plana_cooked_dir}"
        COMMAND $<TARGET_FILE:plana_cooker>
            --input "${_plana_default_gltf}"
            --output "${_plana_cooked_dir}"
            --prefix pbr_test_kit
        COMMAND $<TARGET_FILE:plana_cooker>
            --input "${_plana_mannequin_gltf}"
            --output "${_plana_cooked_dir}"
            --prefix character_mannequin
        COMMAND $<TARGET_FILE:plana_cooker>
            --input "${_plana_mpfb2_human_glb}"
            --output "${_plana_cooked_dir}"
            --prefix mpfb2_human
        COMMAND $<TARGET_FILE:plana_cooker>
            --input "${_plana_vroid_sample_vrm}"
            --output "${_plana_cooked_dir}"
            --prefix vroid_sample_a
        COMMAND $<TARGET_FILE:plana_cooker>
            --input "${_plana_toon_kit_gltf}"
            --output "${_plana_cooked_dir}"
            --prefix toon_test_kit
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/content/cooked"
        COMMAND "${CMAKE_COMMAND}" -E copy_directory
            "${_plana_cooked_dir}"
            "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/content/cooked"
        DEPENDS
            plana_cooker
            "${_plana_default_gltf}"
            "${_plana_mannequin_gltf}"
            "${_plana_mpfb2_human_glb}"
            "${_plana_vroid_sample_vrm}"
            "${_plana_toon_kit_gltf}"
            ${_plana_default_gltf_deps}
        COMMENT "Cooking default glTF/VRM assets (pbr_test_kit, character_mannequin, mpfb2_human, vroid_sample_a, toon_test_kit) into content/cooked"
        VERBATIM
    )
    add_custom_target(plana_cook_default_assets ALL
        DEPENDS "${_plana_cooked_manifest}"
    )
endif()
