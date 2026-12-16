add_compile_definitions(PLANA_LOG_CATEGORY=Render)
add_library(plana_render STATIC
    src/DecalPlan.cpp
    src/GoldenImage.cpp
    src/GpuAssetCache.cpp
    src/GpuAssetCacheMaterials.cpp
    src/GpuAssetCacheMeshes.cpp
    src/GpuAssetCacheTextures.cpp
    src/LightClusters.cpp
    src/LocalShadowAtlas.cpp
    src/MeshLod.cpp
    src/MotionHistory.cpp
    src/ParticleSlots.cpp
    src/ProceduralGeometry.cpp
    src/ProbeGiPlan.cpp
    src/ReflectionProbePlan.cpp
    src/RenderGraph.cpp
    src/Renderer.cpp
    src/RendererCulling.cpp
    src/RendererDecals.cpp
    src/RendererDebugOverlay.cpp
    src/RendererFrame.cpp
    src/RendererInitialize.cpp
    src/RendererParticles.cpp
    src/RendererPipelines.cpp
    src/RendererPipelinesEffects.cpp
    src/RendererPipelinesOverlay.cpp
    src/RendererPipelinesPostProcess.cpp
    src/RendererPipelinesScene.cpp
    src/RendererPipelinesSurfaces.cpp
    src/RendererPostProcess.cpp
    src/RendererProbeGi.cpp
    src/RendererResources.cpp
    src/RendererScene.cpp
    src/RendererScreenReflections.cpp
    src/RendererShadowsAndProbes.cpp
    src/RendererSurfaces.cpp
    src/RendererVolumetrics.cpp
    src/ToneMapLut.cpp
    src/TransparentOrder.cpp
)
add_library(plana::render ALIAS plana_render)
# Shaders: compiled from the Slang sources in development builds; PLANA_SHIPPING builds have no shader compiler and
# read the SPIR-V `plana --cook-shaders` wrote (src/ShaderLoader.h).
if(PLANA_SHIPPING)
    target_sources(plana_render PRIVATE src/ShaderLoaderCooked.cpp)
else()
    target_sources(plana_render PRIVATE src/ShaderLoaderSlang.cpp)
endif()
plana_optimize_in_debug(plana_render)

target_include_directories(plana_render
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_compile_definitions(plana_render
    PRIVATE
        PLANA_SHADER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/shaders"
)

target_link_libraries(plana_render
    PUBLIC
        plana::core
        plana::asset
        plana::rhi
    PRIVATE
        plana::platform
        lodepng
)
