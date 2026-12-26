#pragma once

#include "plana/core/Types.h"

namespace plana::render::interop {

inline constexpr u32 InstanceFlagCastShadow = 1u;
inline constexpr u32 InstanceFlagHasExtra = 2u;
inline constexpr u32 InstanceFlagColor0 = 4u;
inline constexpr u32 InstanceFlagUv1 = 8u;
inline constexpr u32 InstanceVertexFlagsShift = 1u;
inline constexpr u32 InstanceVertexFlagsMask = 7u;
inline constexpr u32 InstanceFlagOverrideShading = 16u;
inline constexpr u32 InstanceOverrideModelShift = 5u;
inline constexpr u32 InstanceOverrideModelMask = 3u;
inline constexpr u32 InstanceFlagDoubleSided = 128u;
inline constexpr u32 InstanceFlagDeformed = 256u;
inline constexpr u32 InstanceFlagAlphaBlend = 1024u;
inline constexpr u32 InstanceFlagHairStencil = 2048u;
inline constexpr u32 InstanceFlagParticle = 4096u;
inline constexpr u32 InstanceFlagOutline = 8192u;
inline constexpr u32 InstanceFlagOutlineNormal = 16384u;
inline constexpr u32 InstanceLodLevelShift = 15u;
inline constexpr u32 InstanceLodLevelMask = 3u;
inline constexpr u32 InstanceFlagCustomShader = 131072u;
inline constexpr u32 InstanceFlagToon = 262144u;
inline constexpr u32 InstanceFlagLightSource = 524288u;
inline constexpr u32 InstanceFlagCasterNeedsFragment = 1048576u;

inline constexpr u32 MaterialFlagAlphaMask = 1u;
inline constexpr u32 MaterialFlagDoubleSided = 2u;
inline constexpr u32 MaterialFlagAlphaBlend = 4u;
inline constexpr u32 MaterialFlagWorldGrid = 8u;

inline constexpr u32 CheckerSquaresPerUv = 8u;

inline constexpr u32 WorldPatternPeriodM = 1024u;
static_assert(WorldPatternPeriodM % CheckerSquaresPerUv == 0u, "the world grid's checker tile must divide the period");
inline constexpr u32 CloudPatternPeriodM = 36000u;

inline constexpr u32 PassFlagSeeThrough = 1u;
inline constexpr u32 PassFlagNoSceneDepth = 2u;
inline constexpr u32 PassFlagNoScreenSpaceTextures = 4u;
inline constexpr u32 PassFlagWireframe = 8u;
inline constexpr u32 PassFlagApplyFog = 16u;

inline constexpr u32 VisualizationModeLit = 0u;
inline constexpr u32 VisualizationModeWorldNormal = 1u;
inline constexpr u32 VisualizationModeOrmMaterial = 2u;
inline constexpr u32 VisualizationModeCsmCascades = 3u;
inline constexpr u32 VisualizationModeScreenOcclusion = 4u;
inline constexpr u32 VisualizationModeToonRamp = 5u;
inline constexpr u32 VisualizationModeToonShadow = 6u;
inline constexpr u32 VisualizationModeToonFaceSdf = 7u;
inline constexpr u32 VisualizationModePartRole = 8u;
inline constexpr u32 VisualizationModeUnlit = 9u;
inline constexpr u32 VisualizationModeBaseColor = 10u;
inline constexpr u32 VisualizationModeLightingOnly = 11u;
inline constexpr u32 VisualizationModeDetailLighting = 12u;
inline constexpr u32 VisualizationModeRoughness = 13u;
inline constexpr u32 VisualizationModeMetallic = 14u;
inline constexpr u32 VisualizationModeShadingModel = 15u;
inline constexpr u32 VisualizationModeWireframe = 16u;
inline constexpr u32 VisualizationModeMeshLod = 17u;
inline constexpr u32 VisualizationModeSceneDepth = 18u;
inline constexpr u32 VisualizationModeMotionVectors = 19u;
inline constexpr u32 VisualizationModeLightComplexity = 20u;
inline constexpr u32 VisualizationModeScreenReflections = 21u;

inline constexpr u32 CullFilterShadowCasters = 1u;
inline constexpr u32 CullFilterSingleSided = 2u;
inline constexpr u32 CullFilterDoubleSided = 4u;
inline constexpr u32 CullFilterOutline = 8u;
inline constexpr u32 CullFilterHairStencil = 16u;
inline constexpr u32 CullFilterStaticOnly = 32u;
inline constexpr u32 CullFilterToon = 64u;
inline constexpr u32 CullFilterWithoutToon = 128u;
inline constexpr u32 CullFilterWithoutLightSources = 256u;
inline constexpr u32 CullFilterDepthOnlyCasters = 512u;
inline constexpr u32 CullFilterFragmentCasters = 1024u;
inline constexpr u32 CullFilterStopsRain = 2048u;

inline constexpr u32 IndirectBucketShadowCascade0 = 0u;
inline constexpr u32 IndirectBucketMain0 = 4u;
inline constexpr u32 MainBucketDoubleSidedBit = 1u;
inline constexpr u32 MainBucketToonBit = 2u;
inline constexpr u32 MainBucketCount = 4u;
inline constexpr u32 IndirectBucketOutline = IndirectBucketMain0 + MainBucketCount;
inline constexpr u32 IndirectBucketHairStencil = IndirectBucketOutline + 1u;
inline constexpr u32 IndirectBucketLocalShadow0 = IndirectBucketHairStencil + 1u;
inline constexpr u32 LocalShadowViewCount = 32u;
inline constexpr u32 IndirectBucketProbeFace0 = IndirectBucketLocalShadow0 + LocalShadowViewCount;
inline constexpr u32 ProbeFaceViewCount = 6u;
inline constexpr u32 IndirectBucketMainLate0 = IndirectBucketProbeFace0 + ProbeFaceViewCount;
inline constexpr u32 IndirectBucketFragmentCascade0 = IndirectBucketMainLate0 + MainBucketCount;
inline constexpr u32 IndirectBucketFragmentLocalShadow0 = IndirectBucketFragmentCascade0 + IndirectBucketMain0;
inline constexpr u32 IndirectBucketSkyCover = IndirectBucketFragmentLocalShadow0 + LocalShadowViewCount;
inline constexpr u32 IndirectBucketFragmentSkyCover = IndirectBucketSkyCover + 1u;
inline constexpr u32 IndirectBucketCount = IndirectBucketFragmentSkyCover + 1u;

inline constexpr u32 GiRayGroupSize = 32u;
inline constexpr u32 GiMaxRaysPerProbe = 256u;
inline constexpr u32 GiIrradianceTexels = 8u;
inline constexpr u32 GiDistanceTexels = 16u;
inline constexpr u32 GiMaxVolumes = 8u;
inline constexpr u32 GiMaxProbes = 16384u;
inline constexpr u32 GiMaxProbesPerAxis = 64u;
inline constexpr u32 GiAtlasProbesPerRow = 128u;

}  // namespace plana::render::interop
