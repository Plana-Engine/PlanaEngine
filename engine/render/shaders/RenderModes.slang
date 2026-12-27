// What render settings and shaders both name. RenderSettings.h and GpuTypes.slang include this file.
#ifdef __cplusplus
#pragma once

#include "plana/core/Types.h"

namespace plana::render {
#endif

// World patterns and what moves with the wind or the rain repeat after this many metres.
static const u32 WorldPatternPeriodM = 1024u;
// The pattern of the high clouds repeats after this distance.
static const u32 CloudTileKm = 36u;

enum class VisualizationMode : u32 {
    Lit,
    WorldNormal,
    OrmMaterial,
    CsmCascades,
    ScreenOcclusion,
    ToonRamp,
    ToonShadow,
    ToonFaceSdf,
    PartRole,
    Unlit,
    BaseColor,
    LightingOnly,
    DetailLighting,
    Roughness,
    Metallic,
    ShadingModel,
    Wireframe,
    MeshLod,
    SceneDepth,
    MotionVectors,
    LightComplexity,
    ScreenReflections,
    ToonTones,
};

enum class SpotBeamMethod : u32 {
    Raymarch,
    Analytic,
};

#ifdef __cplusplus
}  // namespace plana::render
#endif
