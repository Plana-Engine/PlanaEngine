#pragma once

#include "plana/core/Types.h"

// Bit and slot constants shared between the C++ renderer and the Slang shaders. The Slang side
// declares the same names (`PbrCommon.slang`, `PbrLit.slang`, `CullInstances.slang`); the
// `[render][guardrails]` test parses those files and fails when a name or value differs, so add or
// change a constant in both places.
namespace plana::render::interop {

// `GpuInstanceData::Flags` (InstanceFlag* in `PbrCommon.slang`).
inline constexpr u32 InstanceFlagCastShadow = 1u;
// Bits 1..3 carry asset::MeshVertexFlags bits 0..2 (extra stream, COLOR_0, TEXCOORD_1).
inline constexpr u32 InstanceFlagHasExtra = 2u;
inline constexpr u32 InstanceFlagColor0 = 4u;
inline constexpr u32 InstanceFlagUv1 = 8u;
inline constexpr u32 InstanceVertexFlagsShift = 1u;
inline constexpr u32 InstanceVertexFlagsMask = 7u;
// When set, bits 5..6 hold the shading model that replaces the material's own. Two bits hold at most four
// models (asset::ShadingModelId); RendererState.h static_asserts that every model fits the mask.
inline constexpr u32 InstanceFlagOverrideShading = 16u;
inline constexpr u32 InstanceOverrideModelShift = 5u;
inline constexpr u32 InstanceOverrideModelMask = 3u;
inline constexpr u32 InstanceFlagDoubleSided = 128u;
inline constexpr u32 InstanceFlagHasSkinning = 256u;
inline constexpr u32 InstanceFlagHasMorph = 512u;
inline constexpr u32 InstanceFlagAlphaBlend = 1024u;
inline constexpr u32 InstanceFlagHairStencil = 2048u;
// A mesh particle (written each frame by ParticleSimulate.slang MeshUpdateMain): left out of probe captures.
inline constexpr u32 InstanceFlagParticle = 4096u;
inline constexpr u32 InstanceFlagOutline = 8192u;
inline constexpr u32 InstanceFlagOutlineNormal = 16384u;
// Bits 15..16 hold the mesh LOD level the renderer picked (MeshLod visualization mode).
inline constexpr u32 InstanceLodLevelShift = 15u;
inline constexpr u32 InstanceLodLevelMask = 3u;

// `GpuMaterialData::MaterialFlags` (MaterialFlag* in `PbrCommon.slang`).
inline constexpr u32 MaterialFlagAlphaMask = 1u;
inline constexpr u32 MaterialFlagDoubleSided = 2u;
inline constexpr u32 MaterialFlagAlphaBlend = 4u;

// `PbrPushConstants::PassFlags` (PassFlag* in `PbrLit.slang`).
inline constexpr u32 PassFlagSeeThrough = 1u;
inline constexpr u32 PassFlagNoSceneDepth = 2u;
// Transparent and see-through draws: the screen-space occlusion and reflection textures hold the opaque surface behind
// them, so these draws read neither.
inline constexpr u32 PassFlagNoScreenSpaceTextures = 4u;
// Wireframe visualization mode: the line-raster overlay draw outputs the edge color.
inline constexpr u32 PassFlagWireframe = 8u;
// Transparent draws after the fog apply pass: the surface fogs itself at its own depth (FogVolume.slang).
inline constexpr u32 PassFlagApplyFog = 16u;

// `GpuSceneGlobals::VisualizationMode` (VisualizationMode* in `PbrCommon.slang`). The enum
// render::VisualizationMode (RenderSettings.h) names each value.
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

// `CullPushConstants::FilterFlags` (CullFilter* in `CullInstances.slang`): which instances one GPU
// culling dispatch keeps.
inline constexpr u32 CullFilterShadowCasters = 1u;
inline constexpr u32 CullFilterSingleSided = 2u;
inline constexpr u32 CullFilterDoubleSided = 4u;
inline constexpr u32 CullFilterOutline = 8u;
inline constexpr u32 CullFilterHairStencil = 16u;
// Static geometry only (no skinned instances or mesh particles): reflection probe captures leave out characters and
// particles.
inline constexpr u32 CullFilterStaticOnly = 32u;

// Slots of the per-frame indirect draw buffer; each culling dispatch fills one slot. The shadow
// cascades take slots [IndirectViewShadowCascade0, IndirectViewShadowCascade0 + cascade count).
inline constexpr u32 IndirectViewShadowCascade0 = 0u;
inline constexpr u32 IndirectViewMainSingleSided = 4u;
inline constexpr u32 IndirectViewMainDoubleSided = 5u;
inline constexpr u32 IndirectViewOutline = 6u;
inline constexpr u32 IndirectViewHairStencil = 7u;
// Local light shadow atlas tiles (one per spot, six per point light) take slots [IndirectViewLocalShadow0,
// IndirectViewLocalShadow0 + LocalShadowViewCount).
inline constexpr u32 IndirectViewLocalShadow0 = 8u;
inline constexpr u32 LocalShadowViewCount = 32u;
// The six cube faces of the reflection probe captured this frame.
inline constexpr u32 IndirectViewProbeFace0 = IndirectViewLocalShadow0 + LocalShadowViewCount;
inline constexpr u32 ProbeFaceViewCount = 6u;
// Main view instances the late occlusion culling phase found newly visible (OcclusionCulling.slang).
inline constexpr u32 IndirectViewMainLateSingleSided = IndirectViewProbeFace0 + ProbeFaceViewCount;
inline constexpr u32 IndirectViewMainLateDoubleSided = IndirectViewMainLateSingleSided + 1u;
inline constexpr u32 IndirectViewCount = IndirectViewMainLateDoubleSided + 1u;

// Realtime probe GI (Gi* in `ProbeGi.slang`). Each probe traces GiRaysPerProbe rays per update and keeps an
// octahedral map of its irradiance (GiIrradianceTexels squared texels) and of the distance to what it sees
// (GiDistanceTexels squared texels). render::SelectGiVolumes keeps at most GiMaxVolumes volumes and GiMaxProbes
// probes, render::ComputeGiVolumeLayout at most GiMaxProbesPerAxis probes along each axis of a volume.
inline constexpr u32 GiRaysPerProbe = 128u;
inline constexpr u32 GiIrradianceTexels = 8u;
inline constexpr u32 GiDistanceTexels = 16u;
inline constexpr u32 GiMaxVolumes = 8u;
inline constexpr u32 GiMaxProbes = 16384u;
inline constexpr u32 GiMaxProbesPerAxis = 64u;

}  // namespace plana::render::interop
