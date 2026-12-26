#pragma once

#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Result.h"
#include "plana/rhi/Device.h"

namespace plana::render {

struct RendererShaders {
    rhi::ShaderHandle DebugLineVs{};
    rhi::ShaderHandle DebugLineFs{};
    rhi::ShaderHandle CullCs{};
    rhi::ShaderHandle OcclusionCullCs{};
    rhi::ShaderHandle DepthPyramidBuildCs{};
    rhi::ShaderHandle ShadowVs{};
    rhi::ShaderHandle ShadowFs{};
    rhi::ShaderHandle ShadowWithCasterVs{};
    rhi::ShaderHandle ShadowWithCasterFs{};
    rhi::ShaderHandle IblBakeVs{};
    rhi::ShaderHandle IblBakeFs{};
    rhi::ShaderHandle SkyTablesVs{};
    rhi::ShaderHandle SkyTransmittanceFs{};
    rhi::ShaderHandle SkyMultiScatteringFs{};
    rhi::ShaderHandle SkyTableFs{};
    rhi::ShaderHandle AirTableFs{};
    rhi::ShaderHandle SkyCubeFs{};
    rhi::ShaderHandle CloudNoiseFs{};
    rhi::ShaderHandle PbrVs{};
    rhi::ShaderHandle PbrFs{};
    rhi::ShaderHandle PbrWithoutToonFs{};
    rhi::ShaderHandle PbrTransparentFs{};
    rhi::ShaderHandle PbrDepthOnlyFs{};
    rhi::ShaderHandle PbrNormalRoughnessFs{};
    rhi::ShaderHandle PbrGlassNormalRoughnessFs{};
    rhi::ShaderHandle ReflectionDepthCopyFs{};
    rhi::ShaderHandle OutlineVs{};
    rhi::ShaderHandle OutlineFs{};
    rhi::ShaderHandle DofVs{};
    rhi::ShaderHandle DofFs{};
    rhi::ShaderHandle MotionBlurVs{};
    rhi::ShaderHandle MotionBlurFs{};
    rhi::ShaderHandle ReflectionProbeCaptureVs{};
    rhi::ShaderHandle ReflectionProbeCaptureFs{};
    rhi::ShaderHandle ScreenOcclusionVs{};
    rhi::ShaderHandle ScreenOcclusionFs{};
    rhi::ShaderHandle ScreenOcclusionDenoiseFs{};
    rhi::ShaderHandle ScreenReflectionVs{};
    rhi::ShaderHandle ScreenReflectionTraceFs{};
    rhi::ShaderHandle ScreenReflectionTraceWithRaysFs{};
    rhi::ShaderHandle ScreenReflectionResolveFs{};
    rhi::ShaderHandle ScreenReflectionResolveRaysFs{};
    rhi::ShaderHandle SunVisibilityVs{};
    rhi::ShaderHandle SunVisibilityTraceFs{};
    rhi::ShaderHandle SunVisibilityFilterFs{};
    rhi::ShaderHandle RectLightVisibilityVs{};
    rhi::ShaderHandle RectLightVisibilityTraceFs{};
    rhi::ShaderHandle RectLightVisibilityFilterFs{};
    rhi::ShaderHandle GiLookupVs{};
    rhi::ShaderHandle GiLookupFs{};
    rhi::ShaderHandle BloomVs{};
    rhi::ShaderHandle BloomFs{};
    rhi::ShaderHandle BlendPosesCs{};
    rhi::ShaderHandle DeformMeshCs{};
    rhi::ShaderHandle SeaMeshCs{};
    rhi::ShaderHandle SkyboxVs{};
    rhi::ShaderHandle SkyboxFs{};
    rhi::ShaderHandle HistogramBuildCs{};
    rhi::ShaderHandle ExposureAdaptCs{};
    rhi::ShaderHandle LocalExposureBuildCs{};
    rhi::ShaderHandle LocalExposureResolveCs{};
    rhi::ShaderHandle TaaVs{};
    rhi::ShaderHandle TaaFs{};
    rhi::ShaderHandle ToneMapVs{};
    rhi::ShaderHandle ToneMapFs{};
    rhi::ShaderHandle FxaaVs{};
    rhi::ShaderHandle FxaaFs{};
    rhi::ShaderHandle DisplayOutputVs{};
    rhi::ShaderHandle DisplayOutputFs{};
    rhi::ShaderHandle OverlayVs{};
    rhi::ShaderHandle OverlayFs{};
    rhi::ShaderHandle SelectionMaskVs{};
    rhi::ShaderHandle SelectionMaskFs{};
    rhi::ShaderHandle SelectionOutlineVs{};
    rhi::ShaderHandle SelectionOutlineFs{};
    rhi::ShaderHandle FogInjectCs{};
    rhi::ShaderHandle FogIntegrateCs{};
    rhi::ShaderHandle FogTemporalCs{};
    rhi::ShaderHandle FogApplyVs{};
    rhi::ShaderHandle FogApplyFs{};
    rhi::ShaderHandle ParticleSpawnCs{};
    rhi::ShaderHandle ParticleUpdateCs{};
    rhi::ShaderHandle ParticleRibbonCs{};
    rhi::ShaderHandle ParticleMeshUpdateCs{};
    rhi::ShaderHandle ParticleSortLocalCs{};
    rhi::ShaderHandle ParticleSortStepCs{};
    rhi::ShaderHandle ParticleSortMergeCs{};
    rhi::ShaderHandle ParticleSixWayLightCs{};
    rhi::ShaderHandle ParticleRunRangesCs{};
    rhi::ShaderHandle ParticleVs{};
    rhi::ShaderHandle ParticleFs{};
    rhi::ShaderHandle WaterRipplesVs{};
    rhi::ShaderHandle WaterRipplesFs{};
    rhi::ShaderHandle PrecipitationVs{};
    rhi::ShaderHandle PrecipitationFs{};
    rhi::ShaderHandle ParticleRefractionVs{};
    rhi::ShaderHandle ParticleRefractionFs{};
    rhi::ShaderHandle GiTraceCs{};
    rhi::ShaderHandle GiIrradianceBlendCs{};
    rhi::ShaderHandle GiDistanceBlendCs{};
    rhi::ShaderHandle GiRelocateCs{};
    rhi::ShaderHandle GiAtlasVs{};
    rhi::ShaderHandle GiIrradianceAtlasFs{};
    rhi::ShaderHandle GiDistanceAtlasFs{};

    // Of the SPIR-V, in the order of the recipes this device supports.
    std::vector<u64> CodeHashes;
};

struct RendererPipelines {
    rhi::GraphicsPipelineHandle DebugLineDepthPipeline{};
    rhi::GraphicsPipelineHandle DebugLineOverlayPipeline{};
    rhi::ComputePipelineHandle CullPipeline{};
    rhi::ComputePipelineHandle BlendPosesPipeline{};
    rhi::ComputePipelineHandle DeformMeshPipeline{};
    rhi::ComputePipelineHandle SeaMeshPipeline{};
    rhi::ComputePipelineHandle OcclusionCullPipeline{};
    rhi::ComputePipelineHandle DepthPyramidBuildPipeline{};
    rhi::ComputePipelineHandle HistogramBuildPipeline{};
    rhi::ComputePipelineHandle ExposureAdaptPipeline{};
    rhi::ComputePipelineHandle LocalExposureBuildPipeline{};
    rhi::ComputePipelineHandle LocalExposureResolvePipeline{};
    rhi::GraphicsPipelineHandle CsmShadowPipeline{};
    rhi::GraphicsPipelineHandle CsmShadowDepthOnlyPipeline{};
    rhi::GraphicsPipelineHandle CsmShadowWithCasterPipeline{};
    rhi::GraphicsPipelineHandle CsmShadowWithCasterDepthOnlyPipeline{};
    rhi::GraphicsPipelineHandle LocalShadowPipeline{};
    rhi::GraphicsPipelineHandle LocalShadowDepthOnlyPipeline{};
    rhi::GraphicsPipelineHandle LocalShadowWithCasterPipeline{};
    rhi::GraphicsPipelineHandle LocalShadowWithCasterDepthOnlyPipeline{};
    rhi::GraphicsPipelineHandle IblCubeBakePipeline{};
    rhi::GraphicsPipelineHandle SkyTransmittancePipeline{};
    rhi::GraphicsPipelineHandle SkyMultiScatteringPipeline{};
    rhi::GraphicsPipelineHandle SkyTablePipeline{};
    rhi::GraphicsPipelineHandle AirTablePipeline{};
    rhi::GraphicsPipelineHandle SkyCubePipeline{};
    rhi::GraphicsPipelineHandle CloudNoisePipeline{};
    rhi::GraphicsPipelineHandle IblBrdfLutPipeline{};
    rhi::GraphicsPipelineHandle PbrSingleSidedPipeline{};
    rhi::GraphicsPipelineHandle PbrDoubleSidedPipeline{};
    rhi::GraphicsPipelineHandle ReflectionProbeFacePipeline{};
    rhi::GraphicsPipelineHandle PbrWithoutToonSingleSidedPipeline{};
    rhi::GraphicsPipelineHandle PbrWithoutToonDoubleSidedPipeline{};
    rhi::GraphicsPipelineHandle PbrWireframePipeline{};
    rhi::GraphicsPipelineHandle PbrTransparentSingleSidedPipeline{};
    rhi::GraphicsPipelineHandle PbrTransparentDoubleSidedPipeline{};
    rhi::GraphicsPipelineHandle PrepassSolidSingleSidedPipeline{};
    rhi::GraphicsPipelineHandle PrepassSolidDoubleSidedPipeline{};
    rhi::GraphicsPipelineHandle PrepassSingleSidedPipeline{};
    rhi::GraphicsPipelineHandle PrepassDoubleSidedPipeline{};
    rhi::GraphicsPipelineHandle PrepassHairStencilPipeline{};
    rhi::GraphicsPipelineHandle HairDepthOnlyPipeline{};
    rhi::GraphicsPipelineHandle PrepassNormalRoughnessSingleSidedPipeline{};
    rhi::GraphicsPipelineHandle PrepassNormalRoughnessDoubleSidedPipeline{};
    rhi::GraphicsPipelineHandle PrepassNormalRoughnessHairStencilPipeline{};
    rhi::GraphicsPipelineHandle DepthCopyPipeline{};
    rhi::GraphicsPipelineHandle GlassNormalRoughnessSingleSidedPipeline{};
    rhi::GraphicsPipelineHandle GlassNormalRoughnessDoubleSidedPipeline{};
    rhi::GraphicsPipelineHandle CharacterOutlinePipeline{};
    rhi::GraphicsPipelineHandle SeeThroughSingleSidedPipeline{};
    rhi::GraphicsPipelineHandle SeeThroughDoubleSidedPipeline{};
    rhi::GraphicsPipelineHandle DofPipeline{};
    rhi::GraphicsPipelineHandle MotionBlurPipeline{};
    rhi::GraphicsPipelineHandle ReflectionProbeCapturePipeline{};
    rhi::GraphicsPipelineHandle ScreenOcclusionPipeline{};
    rhi::GraphicsPipelineHandle ScreenOcclusionDenoisePipeline{};
    rhi::GraphicsPipelineHandle ScreenReflectionTracePipeline{};
    rhi::GraphicsPipelineHandle ScreenReflectionTraceWithRaysPipeline{};
    rhi::GraphicsPipelineHandle ScreenReflectionResolvePipeline{};
    rhi::GraphicsPipelineHandle ScreenReflectionResolveRaysPipeline{};
    rhi::GraphicsPipelineHandle SunVisibilityTracePipeline{};
    rhi::GraphicsPipelineHandle SunVisibilityFilterPipeline{};
    rhi::GraphicsPipelineHandle RectLightVisibilityTracePipeline{};
    rhi::GraphicsPipelineHandle RectLightVisibilityFilterPipeline{};
    rhi::GraphicsPipelineHandle GiLookupPipeline{};
    rhi::GraphicsPipelineHandle BloomPipeline{};
    rhi::GraphicsPipelineHandle SkyboxPipeline{};
    rhi::GraphicsPipelineHandle TaaPipeline{};
    rhi::GraphicsPipelineHandle ToneMapPipeline{};
    rhi::GraphicsPipelineHandle FxaaPipeline{};
    rhi::GraphicsPipelineHandle DisplayOutputPipeline{};
    rhi::GraphicsPipelineHandle OverlayPipeline{};
    rhi::GraphicsPipelineHandle SelectionMaskPipeline{};
    rhi::GraphicsPipelineHandle SelectionOutlinePipeline{};
    rhi::ComputePipelineHandle FogInjectPipeline{};
    rhi::ComputePipelineHandle FogIntegratePipeline{};
    rhi::ComputePipelineHandle FogTemporalPipeline{};
    rhi::GraphicsPipelineHandle FogApplyPipeline{};
    rhi::GraphicsPipelineHandle ParticlePipeline{};
    rhi::GraphicsPipelineHandle WaterRipplesPipeline{};
    rhi::GraphicsPipelineHandle PrecipitationPipeline{};
    rhi::GraphicsPipelineHandle ParticleRefractionPipeline{};
    rhi::ComputePipelineHandle ParticleSpawnPipeline{};
    rhi::ComputePipelineHandle ParticleUpdatePipeline{};
    rhi::ComputePipelineHandle ParticleRibbonPipeline{};
    rhi::ComputePipelineHandle ParticleMeshUpdatePipeline{};
    rhi::ComputePipelineHandle ParticleSortLocalPipeline{};
    rhi::ComputePipelineHandle ParticleSortStepPipeline{};
    rhi::ComputePipelineHandle ParticleSortMergePipeline{};
    rhi::ComputePipelineHandle ParticleSixWayLightPipeline{};
    rhi::ComputePipelineHandle ParticleRunRangesPipeline{};
    rhi::ComputePipelineHandle GiTracePipeline{};
    rhi::ComputePipelineHandle GiIrradianceBlendPipeline{};
    rhi::ComputePipelineHandle GiDistanceBlendPipeline{};
    rhi::ComputePipelineHandle GiRelocatePipeline{};
    rhi::GraphicsPipelineHandle GiIrradianceAtlasPipeline{};
    rhi::GraphicsPipelineHandle GiDistanceAtlasPipeline{};
};

// What a device must support for a shader or pipeline to be made at all.
enum class DeviceNeed : u8 {
    Nothing,
    RayQuery,
    Wireframe,
};

struct ShaderRecipe {
    std::string_view ModuleName;
    std::string_view FileName;
    std::string_view EntryPoint;
    rhi::ShaderStage Stage = rhi::ShaderStage::Vertex;
    std::string_view DebugName;
    rhi::ShaderHandle RendererShaders::* Slot = nullptr;
    DeviceNeed Needs = DeviceNeed::Nothing;
};

// The fragment constants of PbrLit.slang: `HasDebugViews`.
[[nodiscard]] inline std::vector<u32> PbrFragmentConstants(bool HasDebugViews) {
    return {HasDebugViews ? 1u : 0u};
}

struct PipelineRecipe {
    std::string_view Name;
    std::function<rhi::GraphicsPipelineDescription(const RendererShaders&)> MakeGraphicsDescription{};
    rhi::GraphicsPipelineHandle RendererPipelines::* GraphicsSlot = nullptr;
    std::function<rhi::ComputePipelineDescription(const RendererShaders&)> MakeComputeDescription{};
    rhi::ComputePipelineHandle RendererPipelines::* ComputeSlot = nullptr;
    DeviceNeed Needs = DeviceNeed::Nothing;
    bool ShowsDebugViews = false;
};

class ShaderLoader;

struct LoadedShader {
    // Empty when it could not be loaded; Diagnostics says why.
    std::vector<u32> Spirv;
    std::string Diagnostics;

    [[nodiscard]] u64 HashCode() const;
};

class PipelineRegistry {
public:
    PipelineRegistry();

    [[nodiscard]] std::span<const ShaderRecipe> GetShaderRecipes() const noexcept {
        return Shaders;
    }
    [[nodiscard]] std::span<const PipelineRecipe> GetPipelineRecipes() const noexcept {
        return Pipelines;
    }

    // Makes the shaders whose code is not what they were made of, and the pipelines that use them. Those are all when
    // there are none yet. Returns how many pipelines it made. On a failure everything stays as it was.
    [[nodiscard]] core::Result<u32> Update(
        rhi::Device& Device,
        ShaderLoader& Loader,
        RendererShaders& InOutShaders,
        RendererPipelines& InOutPipelines
    ) const;

    // The pipelines of the recipes that show debug views, with the debug view code in them.
    [[nodiscard]] core::Result<void> CreateDebugViewPipelines(
        rhi::Device& Device,
        const RendererShaders& Shaders,
        RendererPipelines& OutPipelines
    ) const;

    void DestroyPipelines(rhi::Device& Device, RendererPipelines& InOutPipelines) const;

private:
    [[nodiscard]] core::Result<void> CreateChangedShaders(
        rhi::Device& Device,
        std::span<const ShaderRecipe> Recipes,
        std::span<const LoadedShader> Loaded,
        RendererShaders& InOutShaders
    ) const;
    [[nodiscard]] core::Result<u32> CreateChangedPipelines(
        rhi::Device& Device,
        const RendererShaders& Previous,
        const RendererShaders& Shaders,
        RendererPipelines& InOutPipelines
    ) const;
    void DestroyReplaced(rhi::Device& Device, const RendererShaders& Previous, const RendererShaders& Current) const;
    void DestroyReplaced(
        rhi::Device& Device,
        const RendererPipelines& Previous,
        const RendererPipelines& Current
    ) const;

    std::vector<ShaderRecipe> Shaders;
    std::vector<PipelineRecipe> Pipelines;
};

}  // namespace plana::render
