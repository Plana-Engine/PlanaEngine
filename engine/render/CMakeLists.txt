add_compile_definitions(PLANA_LOG_CATEGORY=Render)
add_library(plana_render STATIC
    src/DecalPlan.cpp
    src/FrameRingBuffer.cpp
    src/GoldenImage.cpp
    src/GpuArena.cpp
    src/GpuAssetCache.cpp
    src/GpuAssetCacheMaterials.cpp
    src/GpuAssetCacheMeshes.cpp
    src/GpuAssetCacheTextures.cpp
    src/LightClusters.cpp
    src/LocalLightOrder.cpp
    src/LocalShadowAtlas.cpp
    src/MeshLod.cpp
    src/MotionHistory.cpp
    src/ProceduralGeometry.cpp
    src/ProbeGiPlan.cpp
    src/ReflectionProbePlan.cpp
    src/RenderGraph.cpp
    src/Renderer.cpp
    src/RendererCulling.cpp
    src/RendererDecals.cpp
    src/RendererDeform.cpp
    src/RendererDebugOverlay.cpp
    src/RendererFrame.cpp
    src/RendererIbl.cpp
    src/SkyAtmosphere.cpp
    src/RendererInitialize.cpp
    src/RendererLocalLights.cpp
    src/RendererLookTextures.cpp
    src/RendererObjects.cpp
    src/RendererParticles.cpp
    src/RendererPipelines.cpp
    src/RendererPipelinesEffects.cpp
    src/RendererPipelinesOverlay.cpp
    src/RendererPipelinesPostProcess.cpp
    src/RendererPipelinesScene.cpp
    src/RendererPipelinesSurfaces.cpp
    src/RendererPostProcess.cpp
    src/RendererProbeGi.cpp
    src/RendererRayScene.cpp
    src/RendererReflectionProbes.cpp
    src/RendererResources.cpp
    src/RendererScene.cpp
    src/RendererScreenReflections.cpp
    src/RendererSea.cpp
    src/RendererShadows.cpp
    src/RendererRectLightVisibility.cpp
    src/RendererSunVisibility.cpp
    src/RendererSurfaces.cpp
    src/RendererVolumetrics.cpp
    src/RendererWaterRipples.cpp
    src/RendererWeather.cpp
    src/SampledTexture.cpp
    src/ToneMapLut.cpp
    src/TransparentOrder.cpp
)
add_library(plana::render ALIAS plana_render)
if(PLANA_SHIPPING)
    target_sources(plana_render PRIVATE src/ShaderLoaderCooked.cpp)
else()
    target_sources(plana_render PRIVATE src/ShaderLoaderSlang.cpp src/ShaderSourceDirectory.cpp)
endif()
plana_optimize_in_debug(plana_render)

target_include_directories(plana_render
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

set_source_files_properties(src/ShaderSourceDirectory.cpp PROPERTIES
    COMPILE_DEFINITIONS "PLANA_SHADER_SOURCE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/shaders\""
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
