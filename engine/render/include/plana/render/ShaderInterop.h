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
// models (asset::ShadingModelId); Renderer.cpp static_asserts that every model fits the mask.
inline constexpr u32 InstanceFlagOverrideShading = 16u;
inline constexpr u32 InstanceOverrideModelShift = 5u;
inline constexpr u32 InstanceOverrideModelMask = 3u;
inline constexpr u32 InstanceFlagDoubleSided = 128u;
inline constexpr u32 InstanceFlagHasSkinning = 256u;
inline constexpr u32 InstanceFlagHasMorph = 512u;
inline constexpr u32 InstanceFlagAlphaBlend = 1024u;
inline constexpr u32 InstanceFlagHairStencil = 2048u;
inline constexpr u32 InstanceFlagOutline = 8192u;
inline constexpr u32 InstanceFlagOutlineNormal = 16384u;

// `GpuMaterialData::MaterialFlags` (MaterialFlag* in `PbrCommon.slang`).
inline constexpr u32 MaterialFlagAlphaMask = 1u;
inline constexpr u32 MaterialFlagDoubleSided = 2u;
inline constexpr u32 MaterialFlagAlphaBlend = 4u;

// `PbrPushConstants::PassFlags` (PassFlag* in `PbrLit.slang`).
inline constexpr u32 PassFlagSeeThrough = 1u;
inline constexpr u32 PassFlagNoSceneDepth = 2u;
// Transparent and see-through draws: the screen-space occlusion texture holds the opaque surface behind them.
inline constexpr u32 PassFlagNoScreenOcclusion = 4u;

// `GpuSceneGlobals::DebugViewMode` (DebugView* in `PbrCommon.slang`). Values match world::TuningDebugView;
// RenderSync.cpp static_asserts each pair.
inline constexpr u32 DebugViewLit = 0u;
inline constexpr u32 DebugViewWorldNormal = 1u;
inline constexpr u32 DebugViewOrmMaterial = 2u;
inline constexpr u32 DebugViewCsmCascades = 3u;
inline constexpr u32 DebugViewScreenOcclusion = 4u;
inline constexpr u32 DebugViewToonRamp = 5u;
inline constexpr u32 DebugViewToonShadow = 6u;
inline constexpr u32 DebugViewToonFaceSdf = 7u;
inline constexpr u32 DebugViewPartRole = 8u;

// `CullPushConstants::FilterFlags` (CullFilter* in `CullInstances.slang`): which instances one GPU
// culling dispatch keeps.
inline constexpr u32 CullFilterShadowCasters = 1u;
inline constexpr u32 CullFilterSingleSided = 2u;
inline constexpr u32 CullFilterDoubleSided = 4u;
inline constexpr u32 CullFilterOutline = 8u;
inline constexpr u32 CullFilterHairStencil = 16u;
// Static geometry only (no skinned instances): reflection probe captures leave out characters.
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

}  // namespace plana::render::interop
