#include "RendererPipelines.h"

#include <algorithm>
#include <array>
#include <format>
#include <utility>

#include "RendererGpuTypes.h"
#include "ShaderLoader.h"
#include "plana/asset/AssetFormat.h"
#include "plana/core/Log.h"
#include "plana/core/UiDrawList.h"

namespace plana::render {

namespace {

using Shaders = RendererShaders;
using Pipes = RendererPipelines;
using rhi::ShaderStage;

[[nodiscard]] ShaderRecipe Stage(
    std::string_view ModuleName,
    std::string_view FileName,
    std::string_view EntryPoint,
    ShaderStage StageKind,
    std::string_view DebugName,
    rhi::ShaderHandle Shaders::* Slot
) {
    return ShaderRecipe{
        .ModuleName = ModuleName,
        .FileName = FileName,
        .EntryPoint = EntryPoint,
        .Stage = StageKind,
        .DebugName = DebugName,
        .Slot = Slot,
    };
}

// A compute stage of the ray-traced probe GI (ShaderRecipe::NeedsRayQuery).
[[nodiscard]] ShaderRecipe RayQueryStage(
    std::string_view ModuleName,
    std::string_view FileName,
    std::string_view EntryPoint,
    std::string_view DebugName,
    rhi::ShaderHandle Shaders::* Slot
) {
    ShaderRecipe Recipe = Stage(ModuleName, FileName, EntryPoint, ShaderStage::Compute, DebugName, Slot);
    Recipe.NeedsRayQuery = true;
    return Recipe;
}

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
[[nodiscard]] std::vector<ShaderRecipe> BuildShaderRecipes() {
    // Kept in the original startup order.
    return {
        Stage("DebugLine", "DebugLine.slang", "VertexMain", ShaderStage::Vertex, "DebugLineVS", &Shaders::DebugLineVs),
        Stage(
            "DebugLine",
            "DebugLine.slang",
            "FragmentMain",
            ShaderStage::Fragment,
            "DebugLineFS",
            &Shaders::DebugLineFs
        ),
        Stage(
            "CullInstances",
            "CullInstances.slang",
            "ComputeMain",
            ShaderStage::Compute,
            "CullInstancesCS",
            &Shaders::CullCs
        ),
        Stage(
            "OcclusionCulling",
            "OcclusionCulling.slang",
            "CullMain",
            ShaderStage::Compute,
            "OcclusionCullCS",
            &Shaders::OcclusionCullCs
        ),
        Stage(
            "OcclusionCulling",
            "OcclusionCulling.slang",
            "BuildDepthPyramid",
            ShaderStage::Compute,
            "DepthPyramidBuildCS",
            &Shaders::DepthPyramidBuildCs
        ),
        Stage(
            "ShadowDepth",
            "ShadowDepth.slang",
            "VertexMain",
            ShaderStage::Vertex,
            "ShadowDepthVS",
            &Shaders::ShadowVs
        ),
        Stage(
            "ShadowDepth",
            "ShadowDepth.slang",
            "FragmentMain",
            ShaderStage::Fragment,
            "ShadowDepthFS",
            &Shaders::ShadowFs
        ),
        Stage("IblBake", "IblBake.slang", "VertexMain", ShaderStage::Vertex, "IblBakeVS", &Shaders::IblBakeVs),
        Stage("IblBake", "IblBake.slang", "FragmentMain", ShaderStage::Fragment, "IblBakeFS", &Shaders::IblBakeFs),
        Stage("PbrLit", "PbrLit.slang", "VertexMain", ShaderStage::Vertex, "PbrLitVS", &Shaders::PbrVs),
        Stage("PbrLit", "PbrLit.slang", "FragmentMain", ShaderStage::Fragment, "PbrLitFS", &Shaders::PbrFs),
        Stage(
            "PbrLit",
            "PbrLit.slang",
            "FragmentMainTransparent",
            ShaderStage::Fragment,
            "PbrTransparentFS",
            &Shaders::PbrTransparentFs
        ),
        Stage(
            "PbrLit",
            "PbrLit.slang",
            "FragmentMainDepthOnly",
            ShaderStage::Fragment,
            "PbrDepthOnlyFS",
            &Shaders::PbrDepthOnlyFs
        ),
        Stage(
            "PbrLit",
            "PbrLit.slang",
            "FragmentMainNormalRoughness",
            ShaderStage::Fragment,
            "PbrNormalRoughnessFS",
            &Shaders::PbrNormalRoughnessFs
        ),
        Stage(
            "PbrLit",
            "PbrLit.slang",
            "OutlineVertexMain",
            ShaderStage::Vertex,
            "CharacterOutlineVS",
            &Shaders::OutlineVs
        ),
        Stage(
            "PbrLit",
            "PbrLit.slang",
            "OutlineFragmentMain",
            ShaderStage::Fragment,
            "CharacterOutlineFS",
            &Shaders::OutlineFs
        ),
        Stage("DepthOfField", "DepthOfField.slang", "VertexMain", ShaderStage::Vertex, "BokehDofVS", &Shaders::DofVs),
        Stage(
            "DepthOfField",
            "DepthOfField.slang",
            "FragmentMain",
            ShaderStage::Fragment,
            "BokehDofFS",
            &Shaders::DofFs
        ),
        Stage(
            "MotionBlur",
            "MotionBlur.slang",
            "VertexMain",
            ShaderStage::Vertex,
            "MotionBlurVS",
            &Shaders::MotionBlurVs
        ),
        Stage(
            "MotionBlur",
            "MotionBlur.slang",
            "FragmentMain",
            ShaderStage::Fragment,
            "MotionBlurFS",
            &Shaders::MotionBlurFs
        ),
        Stage(
            "ReflectionProbeCapture",
            "ReflectionProbeCapture.slang",
            "VertexMain",
            ShaderStage::Vertex,
            "ReflectionProbeCaptureVS",
            &Shaders::ReflectionProbeCaptureVs
        ),
        Stage(
            "ReflectionProbeCapture",
            "ReflectionProbeCapture.slang",
            "FragmentMain",
            ShaderStage::Fragment,
            "ReflectionProbeCaptureFS",
            &Shaders::ReflectionProbeCaptureFs
        ),
        Stage(
            "ScreenOcclusion",
            "ScreenOcclusion.slang",
            "VertexMain",
            ShaderStage::Vertex,
            "ScreenOcclusionVS",
            &Shaders::ScreenOcclusionVs
        ),
        Stage(
            "ScreenOcclusion",
            "ScreenOcclusion.slang",
            "OcclusionMain",
            ShaderStage::Fragment,
            "ScreenOcclusionFS",
            &Shaders::ScreenOcclusionFs
        ),
        Stage(
            "ScreenOcclusion",
            "ScreenOcclusion.slang",
            "DenoiseMain",
            ShaderStage::Fragment,
            "ScreenOcclusionDenoiseFS",
            &Shaders::ScreenOcclusionDenoiseFs
        ),
        Stage(
            "ScreenReflections",
            "ScreenReflections.slang",
            "VertexMain",
            ShaderStage::Vertex,
            "ScreenReflectionVS",
            &Shaders::ScreenReflectionVs
        ),
        Stage(
            "ScreenReflections",
            "ScreenReflections.slang",
            "TraceMain",
            ShaderStage::Fragment,
            "ScreenReflectionTraceFS",
            &Shaders::ScreenReflectionTraceFs
        ),
        Stage(
            "ScreenReflections",
            "ScreenReflections.slang",
            "ResolveMain",
            ShaderStage::Fragment,
            "ScreenReflectionResolveFS",
            &Shaders::ScreenReflectionResolveFs
        ),
        Stage("Bloom", "Bloom.slang", "VertexMain", ShaderStage::Vertex, "BloomVS", &Shaders::BloomVs),
        Stage("Bloom", "Bloom.slang", "FragmentMain", ShaderStage::Fragment, "BloomFS", &Shaders::BloomFs),
        Stage("Skybox", "Skybox.slang", "VertexMain", ShaderStage::Vertex, "SkyboxVS", &Shaders::SkyboxVs),
        Stage("Skybox", "Skybox.slang", "FragmentMain", ShaderStage::Fragment, "SkyboxFS", &Shaders::SkyboxFs),
        Stage(
            "LuminanceHistogram",
            "LuminanceHistogram.slang",
            "BuildHistogram",
            ShaderStage::Compute,
            "LuminanceHistogramCS",
            &Shaders::HistogramBuildCs
        ),
        Stage(
            "LuminanceHistogram",
            "LuminanceHistogram.slang",
            "AdaptExposure",
            ShaderStage::Compute,
            "AdaptExposureCS",
            &Shaders::ExposureAdaptCs
        ),
        Stage(
            "Volumetrics",
            "Volumetrics.slang",
            "InjectFroxels",
            ShaderStage::Compute,
            "FogInjectCS",
            &Shaders::FogInjectCs
        ),
        Stage(
            "Volumetrics",
            "Volumetrics.slang",
            "IntegrateFroxels",
            ShaderStage::Compute,
            "FogIntegrateCS",
            &Shaders::FogIntegrateCs
        ),
        Stage(
            "Volumetrics",
            "Volumetrics.slang",
            "TemporalFroxels",
            ShaderStage::Compute,
            "FogTemporalCS",
            &Shaders::FogTemporalCs
        ),
        Stage(
            "Volumetrics",
            "Volumetrics.slang",
            "ApplyVertex",
            ShaderStage::Vertex,
            "FogApplyVS",
            &Shaders::FogApplyVs
        ),
        Stage(
            "Volumetrics",
            "Volumetrics.slang",
            "ApplyFragment",
            ShaderStage::Fragment,
            "FogApplyFS",
            &Shaders::FogApplyFs
        ),
        Stage(
            "ParticleSimulate",
            "ParticleSimulate.slang",
            "SpawnMain",
            ShaderStage::Compute,
            "ParticleSpawnCS",
            &Shaders::ParticleSpawnCs
        ),
        Stage(
            "ParticleSimulate",
            "ParticleSimulate.slang",
            "UpdateMain",
            ShaderStage::Compute,
            "ParticleUpdateCS",
            &Shaders::ParticleUpdateCs
        ),
        Stage(
            "ParticleSimulate",
            "ParticleSimulate.slang",
            "RibbonMain",
            ShaderStage::Compute,
            "ParticleRibbonCS",
            &Shaders::ParticleRibbonCs
        ),
        Stage(
            "ParticleSimulate",
            "ParticleSimulate.slang",
            "MeshUpdateMain",
            ShaderStage::Compute,
            "ParticleMeshUpdateCS",
            &Shaders::ParticleMeshUpdateCs
        ),
        Stage(
            "ParticleSimulate",
            "ParticleSimulate.slang",
            "SortLocalMain",
            ShaderStage::Compute,
            "ParticleSortLocalCS",
            &Shaders::ParticleSortLocalCs
        ),
        Stage(
            "ParticleSimulate",
            "ParticleSimulate.slang",
            "SortStepMain",
            ShaderStage::Compute,
            "ParticleSortStepCS",
            &Shaders::ParticleSortStepCs
        ),
        Stage(
            "ParticleSimulate",
            "ParticleSimulate.slang",
            "SortMergeMain",
            ShaderStage::Compute,
            "ParticleSortMergeCS",
            &Shaders::ParticleSortMergeCs
        ),
        Stage(
            "ParticleSimulate",
            "ParticleSimulate.slang",
            "RunRangesMain",
            ShaderStage::Compute,
            "ParticleRunRangesCS",
            &Shaders::ParticleRunRangesCs
        ),
        Stage("Particles", "Particles.slang", "VertexMain", ShaderStage::Vertex, "ParticlesVS", &Shaders::ParticleVs),
        Stage(
            "Particles",
            "Particles.slang",
            "FragmentMain",
            ShaderStage::Fragment,
            "ParticlesFS",
            &Shaders::ParticleFs
        ),
        Stage("TaaResolve", "TaaResolve.slang", "VertexMain", ShaderStage::Vertex, "TaaResolveVS", &Shaders::TaaVs),
        Stage("TaaResolve", "TaaResolve.slang", "FragmentMain", ShaderStage::Fragment, "TaaResolveFS", &Shaders::TaaFs),
        Stage("ToneMap", "ToneMap.slang", "VertexMain", ShaderStage::Vertex, "ToneMapVS", &Shaders::ToneMapVs),
        Stage("ToneMap", "ToneMap.slang", "FragmentMain", ShaderStage::Fragment, "ToneMapFS", &Shaders::ToneMapFs),
        Stage("Fxaa", "Fxaa.slang", "VertexMain", ShaderStage::Vertex, "FxaaVS", &Shaders::FxaaVs),
        Stage("Fxaa", "Fxaa.slang", "FragmentMain", ShaderStage::Fragment, "FxaaFS", &Shaders::FxaaFs),
        Stage("Overlay2D", "Overlay2D.slang", "VertexMain", ShaderStage::Vertex, "Overlay2DVS", &Shaders::OverlayVs),
        Stage(
            "Overlay2D",
            "Overlay2D.slang",
            "FragmentMain",
            ShaderStage::Fragment,
            "Overlay2DFS",
            &Shaders::OverlayFs
        ),
        Stage(
            "SelectionOutline",
            "SelectionOutline.slang",
            "MaskVertexMain",
            ShaderStage::Vertex,
            "SelectionMaskVS",
            &Shaders::SelectionMaskVs
        ),
        Stage(
            "SelectionOutline",
            "SelectionOutline.slang",
            "MaskFragmentMain",
            ShaderStage::Fragment,
            "SelectionMaskFS",
            &Shaders::SelectionMaskFs
        ),
        Stage(
            "SelectionOutline",
            "SelectionOutline.slang",
            "OutlineVertexMain",
            ShaderStage::Vertex,
            "SelectionOutlineVS",
            &Shaders::SelectionOutlineVs
        ),
        Stage(
            "SelectionOutline",
            "SelectionOutline.slang",
            "OutlineFragmentMain",
            ShaderStage::Fragment,
            "SelectionOutlineFS",
            &Shaders::SelectionOutlineFs
        ),
        RayQueryStage("ProbeGiTrace", "ProbeGiTrace.slang", "TraceMain", "GiTraceCS", &Shaders::GiTraceCs),
        RayQueryStage(
            "ProbeGiUpdate",
            "ProbeGiUpdate.slang",
            "BlendIrradianceMain",
            "GiIrradianceBlendCS",
            &Shaders::GiIrradianceBlendCs
        ),
        RayQueryStage(
            "ProbeGiUpdate",
            "ProbeGiUpdate.slang",
            "BlendDistanceMain",
            "GiDistanceBlendCS",
            &Shaders::GiDistanceBlendCs
        ),
        RayQueryStage("ProbeGiUpdate", "ProbeGiUpdate.slang", "RelocateMain", "GiRelocateCS", &Shaders::GiRelocateCs),
    };
}

[[nodiscard]] std::vector<rhi::VertexAttribute> ShadowVertexAttributes() {
    return {
        {.Location = 0, .AttributeFormat = rhi::Format::RGB32Float, .OffsetBytes = 0},
        {.Location = 1, .AttributeFormat = rhi::Format::RG32Float, .OffsetBytes = 40},
    };
}

[[nodiscard]] std::vector<rhi::VertexAttribute> PbrVertexAttributes() {
    return {
        {.Location = 0, .AttributeFormat = rhi::Format::RGB32Float, .OffsetBytes = 0},
        {.Location = 1, .AttributeFormat = rhi::Format::RGB32Float, .OffsetBytes = 12},
        {.Location = 2, .AttributeFormat = rhi::Format::RGBA32Float, .OffsetBytes = 24},
        {.Location = 3, .AttributeFormat = rhi::Format::RG32Float, .OffsetBytes = 40},
    };
}

[[nodiscard]] rhi::GraphicsPipelineDescription DebugLineDescription(
    const Shaders& S,
    bool DepthTest,
    std::string_view Name
) {
    return rhi::GraphicsPipelineDescription{
        .VertexShader = S.DebugLineVs,
        .FragmentShader = S.DebugLineFs,
        .VertexAttributes =
            {
                {.Location = 0, .AttributeFormat = rhi::Format::RGB32Float, .OffsetBytes = 0},
                {.Location = 1, .AttributeFormat = rhi::Format::RGBA32Float, .OffsetBytes = 12},
            },
        .VertexStrideBytes = sizeof(DebugLineGpuVertex),
        .ColorAttachmentFormats = {rhi::Format::RGBA8Unorm},
        .DepthAttachmentFormat = rhi::Format::D32Float,
        .DepthTestEnable = DepthTest,
        .DepthWriteEnable = false,
        .DepthCompare = rhi::CompareOp::LessOrEqual,
        .Cull = rhi::CullMode::None,
        .Topology = rhi::PrimitiveTopology::LineList,
        .PushConstantBytes = sizeof(GpuLinePushConstants),
        .DebugName = std::string(Name),
    };
}

[[nodiscard]] rhi::GraphicsPipelineDescription PbrOpaqueDescription(
    const Shaders& S,
    rhi::CullMode Cull,
    std::string_view Name
) {
    return rhi::GraphicsPipelineDescription{
        .VertexShader = S.PbrVs,
        .FragmentShader = S.PbrFs,
        .VertexAttributes = PbrVertexAttributes(),
        .VertexStrideBytes = sizeof(asset::PbrStaticVertex),
        .ColorAttachmentFormats = {rhi::Format::RGBA16Float, rhi::Format::RG16Float},
        .DepthAttachmentFormat = rhi::Format::D32Float,
        .DepthTestEnable = true,
        .DepthWriteEnable = true,
        .DepthCompare = rhi::CompareOp::LessOrEqual,
        .Cull = Cull,
        .PushConstantBytes = sizeof(PbrPushConstants),
        .DebugName = std::string(Name),
    };
}

[[nodiscard]] rhi::GraphicsPipelineDescription PbrTransparentDescription(
    const Shaders& S,
    rhi::CullMode Cull,
    std::string_view Name
) {
    return rhi::GraphicsPipelineDescription{
        .VertexShader = S.PbrVs,
        .FragmentShader = S.PbrTransparentFs,
        .VertexAttributes = PbrVertexAttributes(),
        .VertexStrideBytes = sizeof(asset::PbrStaticVertex),
        .ColorAttachmentFormats = {rhi::Format::RGBA16Float},
        .DepthAttachmentFormat = rhi::Format::D32Float,
        .DepthTestEnable = true,
        .DepthWriteEnable = false,
        .DepthCompare = rhi::CompareOp::LessOrEqual,
        .Cull = Cull,
        .AlphaBlendEnable = true,
        .PushConstantBytes = sizeof(PbrPushConstants),
        .DebugName = std::string(Name),
    };
}

// Depth/stencil prepass: depth for Toon rim light / bangs shadow, stencil marks pixels whose front-most
// opaque surface is hair so eyes & eyebrows can be blended through bangs afterwards. WriteNormalRoughness adds the
// thin normal / roughness target screen-space reflections read.
[[nodiscard]] rhi::GraphicsPipelineDescription PrepassDescription(
    const Shaders& S,
    rhi::CullMode Cull,
    bool WriteHairStencil,
    bool WriteNormalRoughness,
    std::string_view Name
) {
    rhi::GraphicsPipelineDescription Description{
        .VertexShader = S.PbrVs,
        .FragmentShader = WriteNormalRoughness ? S.PbrNormalRoughnessFs : S.PbrDepthOnlyFs,
        .VertexAttributes = PbrVertexAttributes(),
        .VertexStrideBytes = sizeof(asset::PbrStaticVertex),
        .ColorAttachmentFormats = {},
        .DepthAttachmentFormat = rhi::Format::D32FloatS8Uint,
        .DepthTestEnable = true,
        .DepthWriteEnable = true,
        .DepthCompare = rhi::CompareOp::LessOrEqual,
        .Cull = Cull,
        .PushConstantBytes = sizeof(PbrPushConstants),
        .DebugName = std::string(Name),
    };
    if (WriteNormalRoughness) {
        Description.ColorAttachmentFormats = {PrepassNormalRoughnessFormat};
    }
    if (WriteHairStencil) {
        Description.Stencil = rhi::StencilState{
            .Enable = true,
            .Compare = rhi::CompareOp::Always,
            .PassOp = rhi::StencilOp::Replace,
            .Reference = StencilRefHair,
        };
    }
    return Description;
}

// Eye / eyebrow see-through: alpha blended over bangs wherever the hair stencil is set.
[[nodiscard]] rhi::GraphicsPipelineDescription SeeThroughDescription(
    const Shaders& S,
    rhi::CullMode Cull,
    std::string_view Name
) {
    rhi::GraphicsPipelineDescription Description = PbrTransparentDescription(S, Cull, Name);
    Description.DepthAttachmentFormat = rhi::Format::D32FloatS8Uint;
    Description.DepthTestEnable = false;
    Description.DepthWriteEnable = false;
    Description.Stencil = rhi::StencilState{
        .Enable = true,
        .Compare = rhi::CompareOp::Equal,
        .WriteMask = 0u,
        .Reference = StencilRefHair,
    };
    return Description;
}

// Full-screen pass: no vertex input, one color target, no depth.
[[nodiscard]] rhi::GraphicsPipelineDescription FullscreenDescription(
    rhi::ShaderHandle Vs,
    rhi::ShaderHandle Fs,
    rhi::Format Target,
    u32 PushBytes,
    std::string_view Name
) {
    return rhi::GraphicsPipelineDescription{
        .VertexShader = Vs,
        .FragmentShader = Fs,
        .ColorAttachmentFormats = {Target},
        .Cull = rhi::CullMode::None,
        .PushConstantBytes = PushBytes,
        .DebugName = std::string(Name),
    };
}

[[nodiscard]] PipelineRecipe Graphics(
    std::string_view Name,
    rhi::GraphicsPipelineHandle Pipes::* Slot,
    std::function<rhi::GraphicsPipelineDescription(const Shaders&)> Make,
    bool RequiredForInitialize = true
) {
    return PipelineRecipe{
        .Name = Name,
        .MakeGraphicsDescription = std::move(Make),
        .GraphicsSlot = Slot,
        .RequiredForInitialize = RequiredForInitialize,
    };
}

[[nodiscard]] PipelineRecipe Compute(
    std::string_view Name,
    rhi::ComputePipelineHandle Pipes::* Slot,
    std::function<rhi::ComputePipelineDescription(const Shaders&)> Make
) {
    return PipelineRecipe{
        .Name = Name,
        .MakeComputeDescription = std::move(Make),
        .ComputeSlot = Slot,
    };
}

// A probe GI compute pipeline (PipelineRecipe::NeedsRayQuery); every GI pass takes GiPushConstants.
[[nodiscard]] PipelineRecipe RayQueryCompute(
    std::string_view Name,
    rhi::ComputePipelineHandle Pipes::* Slot,
    rhi::ShaderHandle Shaders::* ShaderSlot
) {
    PipelineRecipe Recipe = Compute(Name, Slot, [Name, ShaderSlot](const Shaders& S) {
        return rhi::ComputePipelineDescription{
            .ComputeShader = S.*ShaderSlot,
            .PushConstantBytes = sizeof(GiPushConstants),
            .DebugName = std::string(Name),
        };
    });
    Recipe.NeedsRayQuery = true;
    return Recipe;
}

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
[[nodiscard]] std::vector<PipelineRecipe> BuildPipelineRecipes() {
    using rhi::CullMode;
    std::vector<PipelineRecipe> Out;
    Out.reserve(32);

    Out.push_back(Graphics("DebugLineDepthPipeline", &Pipes::DebugLineDepthPipeline, [](const Shaders& S) {
        return DebugLineDescription(S, true, "DebugLineDepthPipeline");
    }));
    Out.push_back(Graphics("DebugLineOverlayPipeline", &Pipes::DebugLineOverlayPipeline, [](const Shaders& S) {
        return DebugLineDescription(S, false, "DebugLineOverlayPipeline");
    }));

    Out.push_back(Compute("GpuCullInstancesPipeline", &Pipes::CullPipeline, [](const Shaders& S) {
        return rhi::ComputePipelineDescription{
            .ComputeShader = S.CullCs,
            .PushConstantBytes = sizeof(CullPushConstants),
            .DebugName = "GpuCullInstancesPipeline",
        };
    }));
    Out.push_back(Compute("OcclusionCullPipeline", &Pipes::OcclusionCullPipeline, [](const Shaders& S) {
        return rhi::ComputePipelineDescription{
            .ComputeShader = S.OcclusionCullCs,
            .PushConstantBytes = sizeof(OcclusionCullPushConstants),
            .DebugName = "OcclusionCullPipeline",
        };
    }));
    Out.push_back(Compute("DepthPyramidBuildPipeline", &Pipes::DepthPyramidBuildPipeline, [](const Shaders& S) {
        return rhi::ComputePipelineDescription{
            .ComputeShader = S.DepthPyramidBuildCs,
            .PushConstantBytes = sizeof(DepthPyramidBuildPushConstants),
            .DebugName = "DepthPyramidBuildPipeline",
        };
    }));
    Out.push_back(Compute("ParticleSpawnPipeline", &Pipes::ParticleSpawnPipeline, [](const Shaders& S) {
        return rhi::ComputePipelineDescription{
            .ComputeShader = S.ParticleSpawnCs,
            .PushConstantBytes = sizeof(ParticleSimulatePushConstants),
            .DebugName = "ParticleSpawnPipeline",
        };
    }));
    Out.push_back(Compute("ParticleUpdatePipeline", &Pipes::ParticleUpdatePipeline, [](const Shaders& S) {
        return rhi::ComputePipelineDescription{
            .ComputeShader = S.ParticleUpdateCs,
            .PushConstantBytes = sizeof(ParticleSimulatePushConstants),
            .DebugName = "ParticleUpdatePipeline",
        };
    }));
    Out.push_back(Compute("ParticleRibbonPipeline", &Pipes::ParticleRibbonPipeline, [](const Shaders& S) {
        return rhi::ComputePipelineDescription{
            .ComputeShader = S.ParticleRibbonCs,
            .PushConstantBytes = sizeof(ParticleSimulatePushConstants),
            .DebugName = "ParticleRibbonPipeline",
        };
    }));
    Out.push_back(Compute("ParticleMeshUpdatePipeline", &Pipes::ParticleMeshUpdatePipeline, [](const Shaders& S) {
        return rhi::ComputePipelineDescription{
            .ComputeShader = S.ParticleMeshUpdateCs,
            .PushConstantBytes = sizeof(ParticleSimulatePushConstants),
            .DebugName = "ParticleMeshUpdatePipeline",
        };
    }));
    Out.push_back(Compute("ParticleSortLocalPipeline", &Pipes::ParticleSortLocalPipeline, [](const Shaders& S) {
        return rhi::ComputePipelineDescription{
            .ComputeShader = S.ParticleSortLocalCs,
            .PushConstantBytes = sizeof(ParticleSimulatePushConstants),
            .DebugName = "ParticleSortLocalPipeline",
        };
    }));
    Out.push_back(Compute("ParticleSortStepPipeline", &Pipes::ParticleSortStepPipeline, [](const Shaders& S) {
        return rhi::ComputePipelineDescription{
            .ComputeShader = S.ParticleSortStepCs,
            .PushConstantBytes = sizeof(ParticleSimulatePushConstants),
            .DebugName = "ParticleSortStepPipeline",
        };
    }));
    Out.push_back(Compute("ParticleSortMergePipeline", &Pipes::ParticleSortMergePipeline, [](const Shaders& S) {
        return rhi::ComputePipelineDescription{
            .ComputeShader = S.ParticleSortMergeCs,
            .PushConstantBytes = sizeof(ParticleSimulatePushConstants),
            .DebugName = "ParticleSortMergePipeline",
        };
    }));
    Out.push_back(Compute("ParticleRunRangesPipeline", &Pipes::ParticleRunRangesPipeline, [](const Shaders& S) {
        return rhi::ComputePipelineDescription{
            .ComputeShader = S.ParticleRunRangesCs,
            .PushConstantBytes = sizeof(ParticleSimulatePushConstants),
            .DebugName = "ParticleRunRangesPipeline",
        };
    }));
    Out.push_back(Compute("LuminanceHistogramPipeline", &Pipes::HistogramBuildPipeline, [](const Shaders& S) {
        return rhi::ComputePipelineDescription{
            .ComputeShader = S.HistogramBuildCs,
            .PushConstantBytes = sizeof(ExposurePushConstants),
            .DebugName = "LuminanceHistogramPipeline",
        };
    }));
    Out.push_back(Compute("ExposureAdaptPipeline", &Pipes::ExposureAdaptPipeline, [](const Shaders& S) {
        return rhi::ComputePipelineDescription{
            .ComputeShader = S.ExposureAdaptCs,
            .PushConstantBytes = sizeof(ExposurePushConstants),
            .DebugName = "ExposureAdaptPipeline",
        };
    }));

    // Sun cascades clamp depth so casters behind a cascade's near plane still land in it (pancaking). Local light
    // tiles are perspective views around the light: with depth clamp, caster triangles that reach behind the light
    // are lost from the tile (a wall taller than the light vanishes from its downward face) and light passes walls.
    const auto ShadowDepthDescription = [](const Shaders& S, bool DepthClamp, const char* DebugName) {
        return rhi::GraphicsPipelineDescription{
            .VertexShader = S.ShadowVs,
            .FragmentShader = S.ShadowFs,
            .VertexAttributes = ShadowVertexAttributes(),
            .VertexStrideBytes = sizeof(asset::PbrStaticVertex),
            .ColorAttachmentFormats = {},
            .DepthAttachmentFormat = rhi::Format::D32Float,
            .DepthTestEnable = true,
            .DepthWriteEnable = true,
            .DepthCompare = rhi::CompareOp::LessOrEqual,
            .Cull = CullMode::None,
            .DepthClampEnable = DepthClamp,
            .DepthBiasEnable = true,
            .DepthBiasConstantFactor = 1.25f,
            .DepthBiasSlopeFactor = 1.75f,
            .PushConstantBytes = sizeof(ShadowPushConstants),
            .DebugName = DebugName,
        };
    };
    Out.push_back(Graphics("CsmShadowDepthPipeline", &Pipes::CsmShadowPipeline, [=](const Shaders& S) {
        return ShadowDepthDescription(S, true, "CsmShadowDepthPipeline");
    }));
    Out.push_back(Graphics("LocalShadowDepthPipeline", &Pipes::LocalShadowPipeline, [=](const Shaders& S) {
        return ShadowDepthDescription(S, false, "LocalShadowDepthPipeline");
    }));
    Out.push_back(Graphics("IblCubeBakePipeline", &Pipes::IblCubeBakePipeline, [](const Shaders& S) {
        return FullscreenDescription(
            S.IblBakeVs,
            S.IblBakeFs,
            rhi::Format::RGBA16Float,
            sizeof(IblBakePushConstants),
            "IblCubeBakePipeline"
        );
    }));
    Out.push_back(Graphics("IblBrdfLutPipeline", &Pipes::IblBrdfLutPipeline, [](const Shaders& S) {
        return FullscreenDescription(
            S.IblBakeVs,
            S.IblBakeFs,
            rhi::Format::RG16Float,
            sizeof(IblBakePushConstants),
            "IblBrdfLutPipeline"
        );
    }));

    Out.push_back(Graphics("PbrSingleSidedPipeline", &Pipes::PbrSingleSidedPipeline, [](const Shaders& S) {
        return PbrOpaqueDescription(S, CullMode::Back, "PbrSingleSidedPipeline");
    }));
    Out.push_back(Graphics("PbrDoubleSidedPipeline", &Pipes::PbrDoubleSidedPipeline, [](const Shaders& S) {
        return PbrOpaqueDescription(S, CullMode::None, "PbrDoubleSidedPipeline");
    }));
    // Wireframe visualization mode: triangle edges drawn over the opaque surfaces (needs fillModeNonSolid, so a device
    // without it only loses that mode).
    Out.push_back(Graphics(
        "PbrWireframePipeline",
        &Pipes::PbrWireframePipeline,
        [](const Shaders& S) {
            rhi::GraphicsPipelineDescription Description =
                PbrOpaqueDescription(S, CullMode::None, "PbrWireframePipeline");
            Description.Wireframe = true;
            Description.DepthWriteEnable = false;
            Description.DepthBiasEnable = true;
            Description.DepthBiasConstantFactor = -4.0f;
            Description.DepthBiasSlopeFactor = -1.5f;
            return Description;
        },
        false
    ));
    Out.push_back(
        Graphics("PbrTransparentSingleSidedPipeline", &Pipes::PbrTransparentSingleSidedPipeline, [](const Shaders& S) {
            return PbrTransparentDescription(S, CullMode::Back, "PbrTransparentSingleSidedPipeline");
        })
    );
    Out.push_back(
        Graphics("PbrTransparentDoubleSidedPipeline", &Pipes::PbrTransparentDoubleSidedPipeline, [](const Shaders& S) {
            return PbrTransparentDescription(S, CullMode::None, "PbrTransparentDoubleSidedPipeline");
        })
    );

    Out.push_back(Graphics(
        "PrepassSingleSidedPipeline",
        &Pipes::PrepassSingleSidedPipeline,
        [](const Shaders& S) {
            return PrepassDescription(S, CullMode::Back, false, false, "PrepassSingleSidedPipeline");
        },
        false
    ));
    Out.push_back(Graphics(
        "PrepassDoubleSidedPipeline",
        &Pipes::PrepassDoubleSidedPipeline,
        [](const Shaders& S) {
            return PrepassDescription(S, CullMode::None, false, false, "PrepassDoubleSidedPipeline");
        },
        false
    ));
    Out.push_back(Graphics(
        "PrepassHairStencilPipeline",
        &Pipes::PrepassHairStencilPipeline,
        [](const Shaders& S) {
            return PrepassDescription(S, CullMode::None, true, false, "PrepassHairStencilPipeline");
        },
        false
    ));

    struct NormalRoughnessPrepass {
        std::string_view Name;
        rhi::GraphicsPipelineHandle Pipes::* Slot;
        CullMode Cull;
        bool WriteHairStencil;
    };
    constexpr std::array<NormalRoughnessPrepass, 3> NormalRoughnessPrepasses{{
        {.Name = "PrepassNormalRoughnessSingleSidedPipeline",
         .Slot = &Pipes::PrepassNormalRoughnessSingleSidedPipeline,
         .Cull = CullMode::Back,
         .WriteHairStencil = false},
        {.Name = "PrepassNormalRoughnessDoubleSidedPipeline",
         .Slot = &Pipes::PrepassNormalRoughnessDoubleSidedPipeline,
         .Cull = CullMode::None,
         .WriteHairStencil = false},
        {.Name = "PrepassNormalRoughnessHairStencilPipeline",
         .Slot = &Pipes::PrepassNormalRoughnessHairStencilPipeline,
         .Cull = CullMode::None,
         .WriteHairStencil = true},
    }};
    for (const NormalRoughnessPrepass& Prepass : NormalRoughnessPrepasses) {
        Out.push_back(Graphics(
            Prepass.Name,
            Prepass.Slot,
            [Prepass](const Shaders& S) {
                return PrepassDescription(S, Prepass.Cull, Prepass.WriteHairStencil, true, Prepass.Name);
            },
            false
        ));
    }

    // CharacterOutlinePass: inverted hull (front-face culled) extruded along smoothed normals.
    Out.push_back(Graphics("CharacterOutlinePipeline", &Pipes::CharacterOutlinePipeline, [](const Shaders& S) {
        rhi::GraphicsPipelineDescription Description =
            PbrOpaqueDescription(S, CullMode::Front, "CharacterOutlinePipeline");
        Description.VertexShader = S.OutlineVs;
        Description.FragmentShader = S.OutlineFs;
        return Description;
    }));
    Out.push_back(Graphics(
        "ToonSeeThroughSingleSidedPipeline",
        &Pipes::SeeThroughSingleSidedPipeline,
        [](const Shaders& S) {
            return SeeThroughDescription(S, CullMode::Back, "ToonSeeThroughSingleSidedPipeline");
        },
        false
    ));
    Out.push_back(Graphics(
        "ToonSeeThroughDoubleSidedPipeline",
        &Pipes::SeeThroughDoubleSidedPipeline,
        [](const Shaders& S) {
            return SeeThroughDescription(S, CullMode::None, "ToonSeeThroughDoubleSidedPipeline");
        },
        false
    ));

    Out.push_back(Graphics("BokehDepthOfFieldPipeline", &Pipes::DofPipeline, [](const Shaders& S) {
        return FullscreenDescription(
            S.DofVs,
            S.DofFs,
            rhi::Format::RGBA16Float,
            sizeof(DofPushConstants),
            "BokehDepthOfFieldPipeline"
        );
    }));
    Out.push_back(Graphics("MotionBlurPipeline", &Pipes::MotionBlurPipeline, [](const Shaders& S) {
        return FullscreenDescription(
            S.MotionBlurVs,
            S.MotionBlurFs,
            rhi::Format::RGBA16Float,
            sizeof(MotionBlurPushConstants),
            "MotionBlurPipeline"
        );
    }));
    Out.push_back(
        Graphics("ReflectionProbeCapturePipeline", &Pipes::ReflectionProbeCapturePipeline, [](const Shaders& S) {
            return FullscreenDescription(
                S.ReflectionProbeCaptureVs,
                S.ReflectionProbeCaptureFs,
                rhi::Format::RGBA16Float,
                sizeof(ReflectionProbeCapturePushConstants),
                "ReflectionProbeCapturePipeline"
            );
        })
    );
    // Screen-space AO + sun contact shadows: optional, a failure only turns the effect off.
    Out.push_back(Graphics(
        "ScreenOcclusionPipeline",
        &Pipes::ScreenOcclusionPipeline,
        [](const Shaders& S) {
            return FullscreenDescription(
                S.ScreenOcclusionVs,
                S.ScreenOcclusionFs,
                rhi::Format::RG16Float,
                sizeof(ScreenOcclusionPushConstants),
                "ScreenOcclusionPipeline"
            );
        },
        false
    ));
    Out.push_back(Graphics(
        "ScreenOcclusionDenoisePipeline",
        &Pipes::ScreenOcclusionDenoisePipeline,
        [](const Shaders& S) {
            return FullscreenDescription(
                S.ScreenOcclusionVs,
                S.ScreenOcclusionDenoiseFs,
                rhi::Format::RG16Float,
                sizeof(ScreenOcclusionPushConstants),
                "ScreenOcclusionDenoisePipeline"
            );
        },
        false
    ));
    // Screen-space reflections: optional, a failure only turns the effect off.
    Out.push_back(Graphics(
        "ScreenReflectionTracePipeline",
        &Pipes::ScreenReflectionTracePipeline,
        [](const Shaders& S) {
            return FullscreenDescription(
                S.ScreenReflectionVs,
                S.ScreenReflectionTraceFs,
                ScreenReflectionFormat,
                sizeof(ScreenReflectionPushConstants),
                "ScreenReflectionTracePipeline"
            );
        },
        false
    ));
    Out.push_back(Graphics(
        "ScreenReflectionResolvePipeline",
        &Pipes::ScreenReflectionResolvePipeline,
        [](const Shaders& S) {
            return FullscreenDescription(
                S.ScreenReflectionVs,
                S.ScreenReflectionResolveFs,
                ScreenReflectionFormat,
                sizeof(ScreenReflectionPushConstants),
                "ScreenReflectionResolvePipeline"
            );
        },
        false
    ));
    Out.push_back(Graphics("DualKawaseBloomPipeline", &Pipes::BloomPipeline, [](const Shaders& S) {
        return FullscreenDescription(
            S.BloomVs,
            S.BloomFs,
            rhi::Format::RGBA16Float,
            sizeof(BloomPushConstants),
            "DualKawaseBloomPipeline"
        );
    }));
    Out.push_back(Graphics("HdrSkyboxPipeline", &Pipes::SkyboxPipeline, [](const Shaders& S) {
        return rhi::GraphicsPipelineDescription{
            .VertexShader = S.SkyboxVs,
            .FragmentShader = S.SkyboxFs,
            .ColorAttachmentFormats = {rhi::Format::RGBA16Float, rhi::Format::RG16Float},
            .DepthAttachmentFormat = rhi::Format::D32Float,
            .DepthTestEnable = true,
            .DepthWriteEnable = false,
            .DepthCompare = rhi::CompareOp::LessOrEqual,
            .Cull = CullMode::None,
            .PushConstantBytes = sizeof(SkyboxPushConstants),
            .DebugName = "HdrSkyboxPipeline",
        };
    }));
    Out.push_back(Compute("FogInjectPipeline", &Pipes::FogInjectPipeline, [](const Shaders& S) {
        return rhi::ComputePipelineDescription{
            .ComputeShader = S.FogInjectCs,
            .PushConstantBytes = sizeof(VolumetricPushConstants),
            .DebugName = "FogInjectPipeline",
        };
    }));
    Out.push_back(Compute("FogIntegratePipeline", &Pipes::FogIntegratePipeline, [](const Shaders& S) {
        return rhi::ComputePipelineDescription{
            .ComputeShader = S.FogIntegrateCs,
            .PushConstantBytes = sizeof(VolumetricPushConstants),
            .DebugName = "FogIntegratePipeline",
        };
    }));
    Out.push_back(Compute("FogTemporalPipeline", &Pipes::FogTemporalPipeline, [](const Shaders& S) {
        return rhi::ComputePipelineDescription{
            .ComputeShader = S.FogTemporalCs,
            .PushConstantBytes = sizeof(VolumetricPushConstants),
            .DebugName = "FogTemporalPipeline",
        };
    }));
    Out.push_back(Graphics("FogApplyPipeline", &Pipes::FogApplyPipeline, [](const Shaders& S) {
        rhi::GraphicsPipelineDescription Description = FullscreenDescription(
            S.FogApplyVs,
            S.FogApplyFs,
            rhi::Format::RGBA16Float,
            sizeof(VolumetricPushConstants),
            "FogApplyPipeline"
        );
        Description.TransmittanceBlendEnable = true;
        return Description;
    }));
    // Particle sprites: the HDR color and the TAA reactive mask (R8), no vertex input or depth attachment (the shader
    // tests the scene depth itself), both blended as dst * a + src so additive and alpha-blended sprites share the
    // pipeline.
    Out.push_back(Graphics("ParticlePipeline", &Pipes::ParticlePipeline, [](const Shaders& S) {
        rhi::GraphicsPipelineDescription Description = FullscreenDescription(
            S.ParticleVs,
            S.ParticleFs,
            rhi::Format::RGBA16Float,
            sizeof(ParticlePushConstants),
            "ParticlePipeline"
        );
        Description.ColorAttachmentFormats.push_back(rhi::Format::R8Unorm);
        Description.TransmittanceBlendEnable = true;
        return Description;
    }));
    Out.push_back(Graphics("TaaResolvePipeline", &Pipes::TaaPipeline, [](const Shaders& S) {
        return FullscreenDescription(
            S.TaaVs,
            S.TaaFs,
            rhi::Format::RGBA16Float,
            sizeof(TaaPushConstants),
            "TaaResolvePipeline"
        );
    }));
    Out.push_back(Graphics("ToneMapPipeline", &Pipes::ToneMapPipeline, [](const Shaders& S) {
        return FullscreenDescription(
            S.ToneMapVs,
            S.ToneMapFs,
            rhi::Format::RGBA8Unorm,
            sizeof(ToneMapPushConstants),
            "ToneMapPipeline"
        );
    }));
    Out.push_back(Graphics("FxaaPipeline", &Pipes::FxaaPipeline, [](const Shaders& S) {
        return FullscreenDescription(
            S.FxaaVs,
            S.FxaaFs,
            rhi::Format::RGBA8Unorm,
            sizeof(FxaaPushConstants),
            "FxaaPipeline"
        );
    }));
    Out.push_back(Graphics("Overlay2DPipeline", &Pipes::OverlayPipeline, [](const Shaders& S) {
        return rhi::GraphicsPipelineDescription{
            .VertexShader = S.OverlayVs,
            .FragmentShader = S.OverlayFs,
            .VertexAttributes =
                {
                    {.Location = 0, .AttributeFormat = rhi::Format::RG32Float, .OffsetBytes = 0},
                    {.Location = 1, .AttributeFormat = rhi::Format::RG32Float, .OffsetBytes = 8},
                    {.Location = 2, .AttributeFormat = rhi::Format::RGBA8Unorm, .OffsetBytes = 16},
                },
            .VertexStrideBytes = sizeof(core::UiVertex),
            .ColorAttachmentFormats = {rhi::Format::RGBA8Unorm},
            .DepthTestEnable = false,
            .DepthWriteEnable = false,
            .Cull = CullMode::None,
            .AlphaBlendEnable = true,
            .PushConstantBytes = sizeof(OverlayPushConstants),
            .DebugName = "Overlay2DPipeline",
        };
    }));
    Out.push_back(Graphics("SelectionMaskPipeline", &Pipes::SelectionMaskPipeline, [](const Shaders& S) {
        return rhi::GraphicsPipelineDescription{
            .VertexShader = S.SelectionMaskVs,
            .FragmentShader = S.SelectionMaskFs,
            .VertexAttributes = ShadowVertexAttributes(),
            .VertexStrideBytes = sizeof(asset::PbrStaticVertex),
            .ColorAttachmentFormats = {rhi::Format::R8Unorm},
            .DepthTestEnable = false,
            .DepthWriteEnable = false,
            .Cull = CullMode::None,
            .PushConstantBytes = sizeof(SelectionOutlinePushConstants),
            .DebugName = "SelectionMaskPipeline",
        };
    }));
    Out.push_back(Graphics("SelectionOutlinePipeline", &Pipes::SelectionOutlinePipeline, [](const Shaders& S) {
        return rhi::GraphicsPipelineDescription{
            .VertexShader = S.SelectionOutlineVs,
            .FragmentShader = S.SelectionOutlineFs,
            .ColorAttachmentFormats = {rhi::Format::RGBA8Unorm},
            .DepthTestEnable = false,
            .DepthWriteEnable = false,
            .Cull = CullMode::None,
            .AlphaBlendEnable = true,
            .PushConstantBytes = sizeof(SelectionOutlinePushConstants),
            .DebugName = "SelectionOutlinePipeline",
        };
    }));
    Out.push_back(RayQueryCompute("GiTracePipeline", &Pipes::GiTracePipeline, &Shaders::GiTraceCs));
    Out.push_back(
        RayQueryCompute("GiIrradianceBlendPipeline", &Pipes::GiIrradianceBlendPipeline, &Shaders::GiIrradianceBlendCs)
    );
    Out.push_back(
        RayQueryCompute("GiDistanceBlendPipeline", &Pipes::GiDistanceBlendPipeline, &Shaders::GiDistanceBlendCs)
    );
    Out.push_back(RayQueryCompute("GiRelocatePipeline", &Pipes::GiRelocatePipeline, &Shaders::GiRelocateCs));
    return Out;
}

}  // namespace

PipelineRegistry::PipelineRegistry()
    : Shaders(BuildShaderRecipes())
    , Pipelines(BuildPipelineRecipes()) {}

bool PipelineRegistry::LoadShaders(
    rhi::Device& Device,
    ShaderLoader& Loader,
    RendererShaders& OutShaders,
    std::string* OutDiagnostics
) const {
    bool AllLoaded = true;
    for (const ShaderRecipe& Recipe : Shaders) {
        if (Recipe.NeedsRayQuery && !Device.GetProperties().SupportsRayQuery) {
            OutShaders.*Recipe.Slot = {};
            continue;
        }
        std::string Diagnostics;
        const std::vector<u32> Spirv = Loader.Load(Recipe, Diagnostics);
        if (Spirv.empty()) {
            PLANA_LOG_ERROR(Render, "Shader load failed ({}:{}): {}", Recipe.FileName, Recipe.EntryPoint, Diagnostics);
            if (OutDiagnostics != nullptr) {
                *OutDiagnostics += std::format("{}:{}: {}\n", Recipe.FileName, Recipe.EntryPoint, Diagnostics);
            }
            OutShaders.*Recipe.Slot = {};
            AllLoaded = false;
            continue;
        }
        OutShaders.*Recipe.Slot = Device.CreateShader(Spirv, Recipe.Stage, Recipe.EntryPoint, Recipe.DebugName);
        AllLoaded = AllLoaded && (OutShaders.*Recipe.Slot).IsValid();
    }
    return AllLoaded;
}

bool PipelineRegistry::CreatePipelines(
    rhi::Device& Device,
    const RendererShaders& ShaderSet,
    RendererPipelines& OutPipelines,
    const RendererPipelines* MustCover,
    std::string* OutDiagnostics
) const {
    bool RequiredOk = true;
    for (const PipelineRecipe& Recipe : Pipelines) {
        if (Recipe.NeedsRayQuery && !Device.GetProperties().SupportsRayQuery) {
            continue;
        }
        bool Created = false;
        if (Recipe.GraphicsSlot != nullptr) {
            OutPipelines.*Recipe.GraphicsSlot =
                Device.CreateGraphicsPipeline(Recipe.MakeGraphicsDescription(ShaderSet));
            Created = (OutPipelines.*Recipe.GraphicsSlot).IsValid();
        } else if (Recipe.ComputeSlot != nullptr) {
            OutPipelines.*Recipe.ComputeSlot = Device.CreateComputePipeline(Recipe.MakeComputeDescription(ShaderSet));
            Created = (OutPipelines.*Recipe.ComputeSlot).IsValid();
        }
        bool Required = Recipe.RequiredForInitialize;
        if (MustCover != nullptr) {
            Required = Required ||
                ((Recipe.GraphicsSlot != nullptr) ? (MustCover->*Recipe.GraphicsSlot).IsValid()
                                                  : (MustCover->*Recipe.ComputeSlot).IsValid());
        }
        if (!Created && Required) {
            PLANA_LOG_ERROR(Render, "Pipeline creation failed: {}", Recipe.Name);
            if (OutDiagnostics != nullptr) {
                *OutDiagnostics += std::format("pipeline creation failed: {}\n", Recipe.Name);
            }
            RequiredOk = false;
        }
    }
    return RequiredOk;
}

void PipelineRegistry::DestroyShaders(rhi::Device& Device, RendererShaders& InOutShaders) const {
    for (const ShaderRecipe& Recipe : Shaders) {
        rhi::ShaderHandle& Slot = InOutShaders.*Recipe.Slot;
        if (Slot.IsValid()) {
            Device.DestroyShader(Slot);
        }
        Slot = {};
    }
}

void PipelineRegistry::DestroyPipelines(rhi::Device& Device, RendererPipelines& InOutPipelines) const {
    for (const PipelineRecipe& Recipe : Pipelines) {
        if (Recipe.GraphicsSlot != nullptr) {
            rhi::GraphicsPipelineHandle& Slot = InOutPipelines.*Recipe.GraphicsSlot;
            if (Slot.IsValid()) {
                Device.DestroyGraphicsPipeline(Slot);
            }
            Slot = {};
        } else if (Recipe.ComputeSlot != nullptr) {
            rhi::ComputePipelineHandle& Slot = InOutPipelines.*Recipe.ComputeSlot;
            if (Slot.IsValid()) {
                Device.DestroyComputePipeline(Slot);
            }
            Slot = {};
        }
    }
}

}  // namespace plana::render
