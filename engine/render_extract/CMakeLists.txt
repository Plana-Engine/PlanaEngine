add_compile_definitions(PLANA_LOG_CATEGORY=Render)
add_library(plana_render_extract STATIC
    src/CameraLensSystems.cpp
    src/GraphicsSettings.cpp
    src/GroundCoverPlacement.cpp
    src/ParticleSystems.cpp
    src/PostProcessVolume.cpp
    src/RenderExtract.cpp
    src/RenderLookTuning.cpp
    src/TerrainMesh.cpp
    src/TerrainTiles.cpp
)
add_library(plana::render_extract ALIAS plana_render_extract)
plana_optimize_in_debug(plana_render_extract)

target_include_directories(plana_render_extract
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(plana_render_extract
    PUBLIC
        plana::asset
        plana::core
        plana::landscape
        plana::platform
        plana::render
        plana::world
    PRIVATE
        plana::particles
        plana::physics
        plana::anim
        plana::cloth
        plana::water
        plana::weather
)
