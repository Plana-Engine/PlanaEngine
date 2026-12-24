add_compile_definitions(PLANA_LOG_CATEGORY=Cooker)
# stb_vorbis (OGG input) compiles in its own target without the engine's warning flags and clang-tidy.
add_library(stb_vorbis_backend STATIC
    src/StbVorbisBackend.cpp
)
target_include_directories(stb_vorbis_backend
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/../../engine/core/include"
    PRIVATE
        "${Stb_INCLUDE_DIR}"
)
target_compile_features(stb_vorbis_backend PUBLIC cxx_std_23)
set_target_properties(stb_vorbis_backend PROPERTIES CXX_CLANG_TIDY "")
if(MSVC)
    target_compile_options(stb_vorbis_backend PRIVATE /W0 /utf-8)
else()
    target_compile_options(stb_vorbis_backend PRIVATE -w)
endif()

add_library(plana_cooker_lib STATIC
    src/AudioCooker.cpp
    src/CookSidecar.cpp
    src/CookerFiles.cpp
    src/GamePackager.cpp
    src/MmdRigCooker.cpp
    src/SkeletonJointOrder.cpp
    src/CookerApp.cpp
    src/GltfAnimationCooker.cpp
    src/GltfCooker.cpp
    src/GltfMaterialCooker.cpp
    src/GltfMeshCooker.cpp
    src/GltfSkinCooker.cpp
    src/HumanoidAutoMapper.cpp
    src/IesProfile.cpp
    src/MaterialCooker.cpp
    src/MeshCooker.cpp
    src/SpringBoneCooker.cpp
    src/StbImageUsage.cpp
    src/TextureBlockEncoder.cpp
    src/TextureCooker.cpp
    src/VideoCooker.cpp
    src/VmdCooker.cpp
    src/WaterFlowCooker.cpp
    src/WaterFlowSimulation.cpp
    src/WaterSurface.cpp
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
        plana::core
        plana::asset
    PRIVATE
        plana::platform
        fastgltf::fastgltf
        meshoptimizer::meshoptimizer
        miniaudio_backend
        stb_vorbis_backend
        Opus::opus
        Microsoft::DirectXTex
)

add_executable(plana_cooker
    src/Main.cpp
)

plana_add_windows_exe_resources(plana_cooker)

set_target_properties(plana_cooker PROPERTIES
    OUTPUT_NAME "plana_cooker"
)

target_link_libraries(plana_cooker
    PRIVATE
        plana::cooker_lib
)

set(_plana_default_gltf "${CMAKE_SOURCE_DIR}/content/models/pbr_test_kit/pbr_test_kit.gltf")
set(_plana_mpfb2_human_glb "${CMAKE_SOURCE_DIR}/content/models/mpfb2_human/mpfb2_human.glb")
set(_plana_ual_mannequin_glb "${CMAKE_SOURCE_DIR}/content/models/ual_mannequin/ual_mannequin.glb")
set(_plana_vroid_sample_vrm "${CMAKE_SOURCE_DIR}/content/models/vroid_sample_a/vroid_sample_a.vrm")
set(_plana_toon_kit_gltf "${CMAKE_SOURCE_DIR}/content/models/toon_test_kit/toon_test_kit.gltf")
set(_plana_lookdev_kit_gltf "${CMAKE_SOURCE_DIR}/content/models/lookdev_kit/lookdev_kit.gltf")
set(_plana_pbr_material_kit_gltf "${CMAKE_SOURCE_DIR}/content/models/pbr_material_kit/pbr_material_kit.gltf")
set(_plana_showcase_glass_gltf
    "${CMAKE_SOURCE_DIR}/content/models/particle_showcase_glass/particle_showcase_glass.gltf"
)
set(_plana_editor_camera_gltf "${CMAKE_SOURCE_DIR}/content/editor/models/editor_camera/editor_camera.gltf")
set(_plana_campfire_gltf "${CMAKE_SOURCE_DIR}/content/models/campfire/campfire.gltf")
# Shipping games load block-compressed textures (BC7 color, BC5 normal maps: a quarter of the GPU memory). Encoding
# takes minutes, so development builds cook RGBA8 into the shared content/cooked and shipping builds cook their own.
if(PLANA_SHIPPING)
    set(_plana_cooked_dir "${CMAKE_BINARY_DIR}/cooked")
    set(_plana_texture_compression --compress-textures)
    # A packaged game has no Editor content.
    set(_plana_editor_camera_command "")
    # plana_cooker --package reads <bin>/content/cooked.
    set(_plana_stage_cooked_commands
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/content/cooked"
        COMMAND "${CMAKE_COMMAND}" -E copy_directory
            "${_plana_cooked_dir}"
            "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/content/cooked"
    )
else()
    set(_plana_cooked_dir "${CMAKE_SOURCE_DIR}/content/cooked")
    set(_plana_texture_compression "")
    set(_plana_editor_camera_command
        COMMAND $<TARGET_FILE:plana_cooker>
            --input "${_plana_editor_camera_gltf}"
            --output "${_plana_cooked_dir}"
            --prefix engine://editor/models/editor_camera
    )
    # Development runs read the source content/cooked (the VFS mounts the checkout above <bin>/content).
    set(_plana_stage_cooked_commands "")
endif()
set(_plana_cooked_manifest "${_plana_cooked_dir}/asset_manifest.json")

if(EXISTS "${_plana_default_gltf}")
    file(GLOB _plana_default_gltf_deps CONFIGURE_DEPENDS
        "${CMAKE_SOURCE_DIR}/content/models/pbr_test_kit/*"
        "${CMAKE_SOURCE_DIR}/content/models/mpfb2_human/*"
        "${CMAKE_SOURCE_DIR}/content/models/ual_mannequin/*"
        "${CMAKE_SOURCE_DIR}/content/models/vroid_sample_a/*"
        "${CMAKE_SOURCE_DIR}/content/models/toon_test_kit/*"
        "${CMAKE_SOURCE_DIR}/content/models/lookdev_kit/*"
        "${CMAKE_SOURCE_DIR}/content/models/pbr_material_kit/*"
        "${CMAKE_SOURCE_DIR}/content/models/particle_showcase_glass/*"
        "${CMAKE_SOURCE_DIR}/content/editor/models/editor_camera/*"
        "${CMAKE_SOURCE_DIR}/content/models/campfire/*"
        "${CMAKE_SOURCE_DIR}/content/models/campfire/textures/*"
    )
    # Engine sample decal textures (content/decals/<name>.png -> cooked key engine://decals/<name>).
    file(GLOB _plana_decal_textures CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/content/decals/*.png")
    set(_plana_decal_texture_commands "")
    foreach(_plana_decal_texture IN LISTS _plana_decal_textures)
        get_filename_component(_plana_decal_texture_name "${_plana_decal_texture}" NAME_WE)
        list(APPEND _plana_decal_texture_commands
            COMMAND $<TARGET_FILE:plana_cooker>
                --input "${_plana_decal_texture}"
                --output "${_plana_cooked_dir}"
                --prefix "engine://decals/${_plana_decal_texture_name}"
                ${_plana_texture_compression}
        )
    endforeach()
    # Engine particle textures (content/particles/textures/<name>.png -> cooked key engine://particles/textures/<name>).
    file(GLOB _plana_particle_textures CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/content/particles/textures/*.png")
    set(_plana_particle_texture_commands "")
    foreach(_plana_particle_texture IN LISTS _plana_particle_textures)
        get_filename_component(_plana_particle_texture_name "${_plana_particle_texture}" NAME_WE)
        list(APPEND _plana_particle_texture_commands
            COMMAND $<TARGET_FILE:plana_cooker>
                --input "${_plana_particle_texture}"
                --output "${_plana_cooked_dir}"
                --prefix "engine://particles/textures/${_plana_particle_texture_name}"
                ${_plana_texture_compression}
        )
    endforeach()
    # Engine spot light cookies (content/lights/cookies/<name>.png -> cooked key engine://lights/cookies/<name>).
    file(GLOB _plana_light_cookies CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/content/lights/cookies/*.png")
    set(_plana_light_cookie_commands "")
    foreach(_plana_light_cookie IN LISTS _plana_light_cookies)
        get_filename_component(_plana_light_cookie_name "${_plana_light_cookie}" NAME_WE)
        list(APPEND _plana_light_cookie_commands
            COMMAND $<TARGET_FILE:plana_cooker>
                --input "${_plana_light_cookie}"
                --output "${_plana_cooked_dir}"
                --prefix "engine://lights/cookies/${_plana_light_cookie_name}"
                ${_plana_texture_compression}
        )
    endforeach()
    # Engine input prompt icons drawn by scripts/content/generate_input_prompt_icons.py
    # (content/ui/input_prompts/<device>/<name>.png -> cooked key engine://ui/input_prompts/<device>/<name>).
    file(GLOB _plana_input_prompt_images CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/content/ui/input_prompts/*/*.png")
    set(_plana_input_prompt_commands "")
    foreach(_plana_input_prompt_image IN LISTS _plana_input_prompt_images)
        get_filename_component(_plana_input_prompt_name "${_plana_input_prompt_image}" NAME_WE)
        get_filename_component(_plana_input_prompt_folder "${_plana_input_prompt_image}" DIRECTORY)
        get_filename_component(_plana_input_prompt_device "${_plana_input_prompt_folder}" NAME)
        list(APPEND _plana_input_prompt_commands
            COMMAND $<TARGET_FILE:plana_cooker>
                --input "${_plana_input_prompt_image}"
                --output "${_plana_cooked_dir}"
                --prefix "engine://ui/input_prompts/${_plana_input_prompt_device}/${_plana_input_prompt_name}"
                ${_plana_texture_compression}
        )
    endforeach()
    # Engine IES light profiles (content/lights/ies/<name>.ies -> cooked key engine://lights/ies/<name>).
    file(GLOB _plana_light_profiles CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/content/lights/ies/*.ies")
    set(_plana_light_profile_commands "")
    foreach(_plana_light_profile IN LISTS _plana_light_profiles)
        get_filename_component(_plana_light_profile_name "${_plana_light_profile}" NAME_WE)
        list(APPEND _plana_light_profile_commands
            COMMAND $<TARGET_FILE:plana_cooker>
                --input "${_plana_light_profile}"
                --output "${_plana_cooked_dir}"
                --prefix "engine://lights/ies/${_plana_light_profile_name}"
        )
    endforeach()
    # Engine HDR panoramas (content/skies/<name>/<name>.hdr -> cooked key engine://skies/<name>).
    file(GLOB _plana_skies CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/content/skies/*/*.hdr")
    set(_plana_sky_commands "")
    foreach(_plana_sky IN LISTS _plana_skies)
        get_filename_component(_plana_sky_name "${_plana_sky}" NAME_WE)
        list(APPEND _plana_sky_commands
            COMMAND $<TARGET_FILE:plana_cooker>
                --input "${_plana_sky}"
                --output "${_plana_cooked_dir}"
                --prefix "engine://skies/${_plana_sky_name}"
        )
    endforeach()
    add_custom_command(
        OUTPUT "${_plana_cooked_manifest}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${_plana_cooked_dir}"
        COMMAND $<TARGET_FILE:plana_cooker>
            --input "${_plana_default_gltf}"
            --output "${_plana_cooked_dir}"
            --prefix engine://models/pbr_test_kit
            ${_plana_texture_compression}
        COMMAND $<TARGET_FILE:plana_cooker>
            --input "${_plana_mpfb2_human_glb}"
            --output "${_plana_cooked_dir}"
            --prefix engine://models/mpfb2_human
            ${_plana_texture_compression}
        COMMAND $<TARGET_FILE:plana_cooker>
            --input "${_plana_ual_mannequin_glb}"
            --output "${_plana_cooked_dir}"
            --prefix engine://models/ual_mannequin
            ${_plana_texture_compression}
        COMMAND $<TARGET_FILE:plana_cooker>
            --input "${_plana_vroid_sample_vrm}"
            --output "${_plana_cooked_dir}"
            --prefix engine://models/vroid_sample_a
            ${_plana_texture_compression}
        COMMAND $<TARGET_FILE:plana_cooker>
            --input "${_plana_toon_kit_gltf}"
            --output "${_plana_cooked_dir}"
            --prefix engine://models/toon_test_kit
            ${_plana_texture_compression}
        COMMAND $<TARGET_FILE:plana_cooker>
            --input "${_plana_lookdev_kit_gltf}"
            --output "${_plana_cooked_dir}"
            --prefix engine://models/lookdev_kit
            ${_plana_texture_compression}
        COMMAND $<TARGET_FILE:plana_cooker>
            --input "${_plana_pbr_material_kit_gltf}"
            --output "${_plana_cooked_dir}"
            --prefix engine://models/pbr_material_kit
            ${_plana_texture_compression}
        COMMAND $<TARGET_FILE:plana_cooker>
            --input "${_plana_showcase_glass_gltf}"
            --output "${_plana_cooked_dir}"
            --prefix engine://models/particle_showcase_glass
            ${_plana_texture_compression}
        ${_plana_editor_camera_command}
        COMMAND $<TARGET_FILE:plana_cooker>
            --input "${_plana_campfire_gltf}"
            --output "${_plana_cooked_dir}"
            --prefix engine://models/campfire
            ${_plana_texture_compression}
        ${_plana_decal_texture_commands}
        ${_plana_particle_texture_commands}
        ${_plana_light_cookie_commands}
        ${_plana_input_prompt_commands}
        ${_plana_light_profile_commands}
        ${_plana_sky_commands}
        ${_plana_stage_cooked_commands}
        DEPENDS
            plana_cooker
            "${_plana_default_gltf}"
            "${_plana_mpfb2_human_glb}"
            "${_plana_ual_mannequin_glb}"
            "${_plana_vroid_sample_vrm}"
            "${_plana_toon_kit_gltf}"
            "${_plana_lookdev_kit_gltf}"
            "${_plana_pbr_material_kit_gltf}"
            "${_plana_showcase_glass_gltf}"
            "${_plana_editor_camera_gltf}"
            "${_plana_campfire_gltf}"
            ${_plana_default_gltf_deps}
            ${_plana_decal_textures}
            ${_plana_particle_textures}
            ${_plana_light_cookies}
            ${_plana_input_prompt_images}
            ${_plana_light_profiles}
            ${_plana_skies}
        COMMENT "Cooking default glTF/VRM assets (pbr_test_kit, mpfb2_human, ual_mannequin, vroid_sample_a, toon_test_kit, lookdev_kit, pbr_material_kit, particle_showcase_glass, editor_camera, campfire), particle textures, light cookies, input prompt icons, IES light profiles and HDR skies into ${_plana_cooked_dir}"
        VERBATIM
    )
    add_custom_target(plana_cook_default_assets ALL
        DEPENDS "${_plana_cooked_manifest}"
    )
endif()
