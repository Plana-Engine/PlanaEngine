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
    src/FbxAnimations.cpp
    src/FbxMaterials.cpp
    src/FbxMeshes.cpp
    src/FbxToGltf.cpp
    src/GamePackager.cpp
    src/GlbWriter.cpp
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
    src/SeaShoreCooker.cpp
    src/SpringBoneCooker.cpp
    src/StbImageUsage.cpp
    src/TerrainGrid.cpp
    src/TextureBlockEncoder.cpp
    src/TextureCooker.cpp
    src/UsedEngineAssets.cpp
    src/VideoCooker.cpp
    src/VmdCooker.cpp
    src/WaterFlowCooker.cpp
    src/WaterFlowSimulation.cpp
    src/WaterSurface.cpp
)
add_library(plana::cooker_lib ALIAS plana_cooker_lib)
plana_optimize_in_debug(plana_cooker_lib)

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
        ufbx::ufbx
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

# Cooks depend on this stamp instead of the program: an engine change that leaves the cooker's code alone links the same
# bytes again (/Brepro; GNU linkers always do) and must not cook every asset again.
if(MSVC)
    target_link_options(plana_cooker PRIVATE /INCREMENTAL:NO /OPT:REF /Brepro)
    # Linking over an existing PDB counts up the PDB age stored in the program.
    add_custom_command(TARGET plana_cooker PRE_LINK
        COMMAND "${CMAKE_COMMAND}" -E rm -f "$<TARGET_PDB_FILE:plana_cooker>"
        VERBATIM
    )
endif()
set(PLANA_COOKER_STAMP "${CMAKE_CURRENT_BINARY_DIR}/plana_cooker.stamp")
set(PLANA_COOKER_STAMP "${PLANA_COOKER_STAMP}" PARENT_SCOPE)
add_custom_command(
    OUTPUT "${PLANA_COOKER_STAMP}"
    COMMAND "${CMAKE_COMMAND}"
        "-DPLANA_PROGRAM_FILES=$<TARGET_FILE:plana_cooker>;$<TARGET_RUNTIME_DLLS:plana_cooker>"
        "-DPLANA_OUTPUT_FILE=${PLANA_COOKER_STAMP}"
        -P "${PROJECT_SOURCE_DIR}/cmake/WriteProgramHash.cmake"
    DEPENDS plana_cooker "${PROJECT_SOURCE_DIR}/cmake/WriteProgramHash.cmake"
    COMMENT "Checking whether the cooker changed"
    VERBATIM
)
add_custom_target(plana_cooker_stamp DEPENDS "${PLANA_COOKER_STAMP}")

# Shipping textures differ (cmake/PlanaCook.cmake), so shipping builds cook into a folder of their own.
if(PLANA_SHIPPING)
    set(_plana_cooked_dir "${CMAKE_BINARY_DIR}/cooked")
    set(_plana_stamp_dir "${CMAKE_BINARY_DIR}/cooked_stamps")
else()
    # Development runs read the source content/cooked (the VFS mounts the checkout above <bin>/content).
    set(_plana_cooked_dir "${CMAKE_SOURCE_DIR}/content/cooked")
    set(_plana_stamp_dir "${_plana_cooked_dir}/stamps")
endif()

set(_plana_stamps "")
set(_plana_cook_keys "")
# Cooks SOURCE (a path in content/) to engine://KEY.
macro(_plana_cook_engine_asset SOURCE KEY)
    plana_cook_asset(_plana_stamps
        SOURCE "${CMAKE_SOURCE_DIR}/content/${SOURCE}"
        KEY "engine://${KEY}"
        COOKED_DIR "${_plana_cooked_dir}"
        STAMP_DIR "${_plana_stamp_dir}"
        DEPENDS ${ARGN}
    )
    list(APPEND _plana_cook_keys "  \"${SOURCE}\": \"engine://${KEY}\"")
endmacro()

foreach(_plana_model IN ITEMS
    pbr_test_kit/pbr_test_kit.gltf
    mpfb2_human/mpfb2_human.glb
    ual_mannequin/ual_mannequin.glb
    vroid_sample_a/vroid_sample_a.vrm
    toon_test_kit/toon_test_kit.gltf
    lookdev_kit/lookdev_kit.gltf
    pbr_material_kit/pbr_material_kit.gltf
    particle_showcase_glass/particle_showcase_glass.gltf
    campfire/campfire.gltf
)
    get_filename_component(_plana_model_name "${_plana_model}" NAME_WE)
    file(GLOB_RECURSE _plana_model_files CONFIGURE_DEPENDS LIST_DIRECTORIES FALSE
        "${CMAKE_SOURCE_DIR}/content/models/${_plana_model_name}/*")
    _plana_cook_engine_asset("models/${_plana_model}" "models/${_plana_model_name}" ${_plana_model_files})
endforeach()

# A packaged game has no Editor content.
if(NOT PLANA_SHIPPING)
    file(GLOB _plana_editor_camera_files CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/content/editor/models/editor_camera/*")
    _plana_cook_engine_asset(
        "editor/models/editor_camera/editor_camera.gltf" "editor/models/editor_camera" ${_plana_editor_camera_files}
    )
    file(GLOB _plana_editor_images CONFIGURE_DEPENDS RELATIVE "${CMAKE_SOURCE_DIR}/content"
        "${CMAKE_SOURCE_DIR}/content/editor/ui/images/*.png")
endif()

# Decals, textures, materials, light cookies, input prompt icons (scripts/content/generate_input_prompt_icons.py), IES
# light profiles and the Editor's images: the key is the path in content/ without the extension.
file(GLOB _plana_single_files CONFIGURE_DEPENDS RELATIVE "${CMAKE_SOURCE_DIR}/content"
    "${CMAKE_SOURCE_DIR}/content/decals/*.png"
    "${CMAKE_SOURCE_DIR}/content/particles/textures/*.png"
    "${CMAKE_SOURCE_DIR}/content/textures/*/*.png"
    "${CMAKE_SOURCE_DIR}/content/materials/*/*.material.json"
    "${CMAKE_SOURCE_DIR}/content/lights/cookies/*.png"
    "${CMAKE_SOURCE_DIR}/content/ui/input_prompts/*/*.png"
    "${CMAKE_SOURCE_DIR}/content/lights/ies/*.ies"
)
foreach(_plana_file IN LISTS _plana_single_files _plana_editor_images)
    string(REGEX REPLACE "(\\.material)?\\.[A-Za-z0-9]+$" "" _plana_key "${_plana_file}")
    _plana_cook_engine_asset("${_plana_file}" "${_plana_key}")
endforeach()

# HDR panoramas (content/skies/<name>/<name>.hdr -> engine://skies/<name>).
file(GLOB _plana_skies CONFIGURE_DEPENDS RELATIVE "${CMAKE_SOURCE_DIR}/content" "${CMAKE_SOURCE_DIR}/content/skies/*/*.hdr")
foreach(_plana_sky IN LISTS _plana_skies)
    get_filename_component(_plana_sky_name "${_plana_sky}" NAME_WE)
    _plana_cook_engine_asset("${_plana_sky}" "skies/${_plana_sky_name}")
endforeach()

# A running engine cooks a changed one of these by itself (runtime::ReadEngineCookKeys).
list(JOIN _plana_cook_keys ",\n" _plana_cook_keys)
file(CONFIGURE
    OUTPUT "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/engine_cook_keys.json"
    CONTENT "{\n${_plana_cook_keys}\n}\n"
    @ONLY)

if(PLANA_SHIPPING)
    # plana_cooker --package reads <bin>/content/cooked.
    set(_plana_staged_stamp "${_plana_stamp_dir}/staged.stamp")
    add_custom_command(
        OUTPUT "${_plana_staged_stamp}"
        COMMAND "${CMAKE_COMMAND}" -E copy_directory
            "${_plana_cooked_dir}"
            "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/content/cooked"
        COMMAND "${CMAKE_COMMAND}" -E touch "${_plana_staged_stamp}"
        DEPENDS ${_plana_stamps}
        COMMENT "Staging the engine's cooked assets"
        VERBATIM
    )
    list(APPEND _plana_stamps "${_plana_staged_stamp}")
endif()
add_custom_target(plana_cook_default_assets ALL DEPENDS ${_plana_stamps})
# The engine opens these assets, so building it alone (scripts/dev/launcher.ps1) cooks the changed ones too.
if(TARGET plana_cli)
    add_dependencies(plana_cli plana_cook_default_assets)
endif()
if(NOT PLANA_SHIPPING)
    add_custom_target(plana_check_engine_names ALL
        COMMAND $<TARGET_FILE:plana_cooker>
            --check-engine "${CMAKE_SOURCE_DIR}/engine"
            --input "${CMAKE_SOURCE_DIR}/content"
        COMMENT "Checking the cooked engine assets that engine code names"
        VERBATIM
    )
    add_dependencies(plana_check_engine_names plana_cooker plana_cook_default_assets)
endif()
