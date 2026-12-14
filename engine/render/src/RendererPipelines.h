#pragma once

// Shader + pipeline recipes of the Renderer. Every shader stage and pipeline the renderer uses is one
// named recipe (module, entry point, stage, pipeline state), so the whole set can be compiled at startup and
// any single recipe can be run again later (shader Hot Reload) without duplicating the creation code.

#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/rhi/Device.h"
#include "plana/rhi/ShaderCompiler.h"

namespace plana::render {

// Compiled shader modules used by the renderer's pipelines.
struct RendererShaders {
    rhi::ShaderHandle DebugLineVs{};
    rhi::ShaderHandle DebugLineFs{};
    rhi::ShaderHandle CullCs{};
    rhi::ShaderHandle OcclusionCullCs{};
    rhi::ShaderHandle DepthPyramidBuildCs{};
    rhi::ShaderHandle ShadowVs{};
    rhi::ShaderHandle ShadowFs{};
    rhi::ShaderHandle IblBakeVs{};
    rhi::ShaderHandle IblBakeFs{};
    rhi::ShaderHandle PbrVs{};
    rhi::ShaderHandle PbrFs{};
    rhi::ShaderHandle PbrTransparentFs{};
    rhi::ShaderHandle PbrDepthOnlyFs{};
    rhi::ShaderHandle PbrNormalRoughnessFs{};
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
    rhi::ShaderHandle ScreenReflectionResolveFs{};
    rhi::ShaderHandle BloomVs{};
    rhi::ShaderHandle BloomFs{};
    rhi::ShaderHandle SkyboxVs{};
    rhi::ShaderHandle SkyboxFs{};
    rhi::ShaderHandle HistogramBuildCs{};
    rhi::ShaderHandle ExposureAdaptCs{};
    rhi::ShaderHandle TaaVs{};
    rhi::ShaderHandle TaaFs{};
    rhi::ShaderHandle ToneMapVs{};
    rhi::ShaderHandle ToneMapFs{};
    rhi::ShaderHandle FxaaVs{};
    rhi::ShaderHandle FxaaFs{};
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
    rhi::ShaderHandle ParticleRunRangesCs{};
    rhi::ShaderHandle ParticleVs{};
    rhi::ShaderHandle ParticleFs{};
    rhi::ShaderHandle GiTraceCs{};
    rhi::ShaderHandle GiIrradianceBlendCs{};
    rhi::ShaderHandle GiDistanceBlendCs{};
    rhi::ShaderHandle GiRelocateCs{};
};

// Pipelines built from RendererShaders.
struct RendererPipelines {
    rhi::GraphicsPipelineHandle DebugLineDepthPipeline{};
    rhi::GraphicsPipelineHandle DebugLineOverlayPipeline{};
    rhi::ComputePipelineHandle CullPipeline{};
    rhi::ComputePipelineHandle OcclusionCullPipeline{};
    rhi::ComputePipelineHandle DepthPyramidBuildPipeline{};
    rhi::ComputePipelineHandle HistogramBuildPipeline{};
    rhi::ComputePipelineHandle ExposureAdaptPipeline{};
    rhi::GraphicsPipelineHandle ShadowPipeline{};
    rhi::GraphicsPipelineHandle IblCubeBakePipeline{};
    rhi::GraphicsPipelineHandle IblBrdfLutPipeline{};
    rhi::GraphicsPipelineHandle PbrSingleSidedPipeline{};
    rhi::GraphicsPipelineHandle PbrDoubleSidedPipeline{};
    rhi::GraphicsPipelineHandle PbrWireframePipeline{};
    rhi::GraphicsPipelineHandle PbrTransparentSingleSidedPipeline{};
    rhi::GraphicsPipelineHandle PbrTransparentDoubleSidedPipeline{};
    rhi::GraphicsPipelineHandle PrepassSingleSidedPipeline{};
    rhi::GraphicsPipelineHandle PrepassDoubleSidedPipeline{};
    rhi::GraphicsPipelineHandle PrepassHairStencilPipeline{};
    // The same three prepass draws that also write the thin normal / roughness target (screen-space reflections).
    rhi::GraphicsPipelineHandle PrepassNormalRoughnessSingleSidedPipeline{};
    rhi::GraphicsPipelineHandle PrepassNormalRoughnessDoubleSidedPipeline{};
    rhi::GraphicsPipelineHandle PrepassNormalRoughnessHairStencilPipeline{};
    rhi::GraphicsPipelineHandle CharacterOutlinePipeline{};
    rhi::GraphicsPipelineHandle SeeThroughSingleSidedPipeline{};
    rhi::GraphicsPipelineHandle SeeThroughDoubleSidedPipeline{};
    rhi::GraphicsPipelineHandle DofPipeline{};
    rhi::GraphicsPipelineHandle MotionBlurPipeline{};
    rhi::GraphicsPipelineHandle ReflectionProbeCapturePipeline{};
    rhi::GraphicsPipelineHandle ScreenOcclusionPipeline{};
    rhi::GraphicsPipelineHandle ScreenOcclusionDenoisePipeline{};
    rhi::GraphicsPipelineHandle ScreenReflectionTracePipeline{};
    rhi::GraphicsPipelineHandle ScreenReflectionResolvePipeline{};
    rhi::GraphicsPipelineHandle BloomPipeline{};
    rhi::GraphicsPipelineHandle SkyboxPipeline{};
    rhi::GraphicsPipelineHandle TaaPipeline{};
    rhi::GraphicsPipelineHandle ToneMapPipeline{};
    rhi::GraphicsPipelineHandle FxaaPipeline{};
    rhi::GraphicsPipelineHandle OverlayPipeline{};
    rhi::GraphicsPipelineHandle SelectionMaskPipeline{};
    rhi::GraphicsPipelineHandle SelectionOutlinePipeline{};
    rhi::ComputePipelineHandle FogInjectPipeline{};
    rhi::ComputePipelineHandle FogIntegratePipeline{};
    rhi::ComputePipelineHandle FogTemporalPipeline{};
    rhi::GraphicsPipelineHandle FogApplyPipeline{};
    rhi::GraphicsPipelineHandle ParticlePipeline{};
    rhi::ComputePipelineHandle ParticleSpawnPipeline{};
    rhi::ComputePipelineHandle ParticleUpdatePipeline{};
    rhi::ComputePipelineHandle ParticleRibbonPipeline{};
    rhi::ComputePipelineHandle ParticleMeshUpdatePipeline{};
    rhi::ComputePipelineHandle ParticleSortLocalPipeline{};
    rhi::ComputePipelineHandle ParticleSortStepPipeline{};
    rhi::ComputePipelineHandle ParticleSortMergePipeline{};
    rhi::ComputePipelineHandle ParticleRunRangesPipeline{};
    rhi::ComputePipelineHandle GiTracePipeline{};
    rhi::ComputePipelineHandle GiIrradianceBlendPipeline{};
    rhi::ComputePipelineHandle GiDistanceBlendPipeline{};
    rhi::ComputePipelineHandle GiRelocatePipeline{};
};

// One shader stage: Slang module/file/entry point compiled into a RendererShaders slot.
struct ShaderRecipe {
    std::string_view ModuleName;
    std::string_view FileName;
    std::string_view EntryPoint;
    rhi::ShaderStage Stage = rhi::ShaderStage::Vertex;
    std::string_view DebugName;
    rhi::ShaderHandle RendererShaders::* Slot = nullptr;
    // Uses ray queries or serves a pass that does: compiled only on a device with GetProperties().SupportsRayQuery
    // (the slot stays invalid elsewhere).
    bool NeedsRayQuery = false;
};

// One pipeline: builds its desc from the compiled shaders and fills a RendererPipelines slot.
struct PipelineRecipe {
    std::string_view Name;
    // Exactly one of the graphics or compute pair is set.
    std::function<rhi::GraphicsPipelineDescription(const RendererShaders&)> MakeGraphicsDescription{};
    rhi::GraphicsPipelineHandle RendererPipelines::* GraphicsSlot = nullptr;
    std::function<rhi::ComputePipelineDescription(const RendererShaders&)> MakeComputeDescription{};
    rhi::ComputePipelineHandle RendererPipelines::* ComputeSlot = nullptr;
    // Renderer initialization fails when a required pipeline cannot be created.
    bool RequiredForInitialize = true;
    // Built from NeedsRayQuery shaders: created only on a device with GetProperties().SupportsRayQuery.
    bool NeedsRayQuery = false;
};

struct ShaderCompileEnvironment {
    std::filesystem::path ShaderDirectory;
    std::vector<std::string> SearchPaths;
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

    // Compiles every shader recipe into OutShaders. Logs each failure (and appends it to OutDiagnostics when
    // given) and returns false if any stage failed.
    [[nodiscard]] bool CompileShaders(
        rhi::Device& Device,
        rhi::ShaderCompiler& Compiler,
        const ShaderCompileEnvironment& Environment,
        RendererShaders& OutShaders,
        std::string* OutDiagnostics = nullptr
    ) const;

    // Creates every pipeline recipe. Returns false if a RequiredForInitialize pipeline could not be created, or, when
    // MustCover is given, a pipeline that is valid in MustCover (a shader Hot Reload must not lose one).
    [[nodiscard]] bool CreatePipelines(
        rhi::Device& Device,
        const RendererShaders& Shaders,
        RendererPipelines& OutPipelines,
        const RendererPipelines* MustCover = nullptr,
        std::string* OutDiagnostics = nullptr
    ) const;

    // Queues every valid handle of the set for deferred deletion and resets the slots.
    void DestroyShaders(rhi::Device& Device, RendererShaders& InOutShaders) const;
    void DestroyPipelines(rhi::Device& Device, RendererPipelines& InOutPipelines) const;

private:
    std::vector<ShaderRecipe> Shaders;
    std::vector<PipelineRecipe> Pipelines;
};

}  // namespace plana::render
