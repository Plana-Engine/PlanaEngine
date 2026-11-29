add_library(plana_cooker_lib STATIC
    src/CookerApp.cpp
    src/GltfCooker.cpp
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
set(_plana_cooked_dir "${CMAKE_SOURCE_DIR}/content/cooked")
set(_plana_cooked_manifest "${_plana_cooked_dir}/asset_manifest.json")

if(EXISTS "${_plana_default_gltf}")
    file(GLOB _plana_default_gltf_deps
        "${CMAKE_SOURCE_DIR}/content/models/pbr_test_kit/*"
        "${CMAKE_SOURCE_DIR}/content/models/character_mannequin/*"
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
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/content/cooked"
        COMMAND "${CMAKE_COMMAND}" -E copy_directory
            "${_plana_cooked_dir}"
            "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/content/cooked"
        DEPENDS
            plana_cooker
            "${_plana_default_gltf}"
            "${_plana_mannequin_gltf}"
            ${_plana_default_gltf_deps}
        COMMENT "Cooking default glTF assets (pbr_test_kit + character_mannequin) into content/cooked"
        VERBATIM
    )
    add_custom_target(plana_cook_default_assets ALL
        DEPENDS "${_plana_cooked_manifest}"
    )
endif()
