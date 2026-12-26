#include <string>
#include <string_view>
#include <vector>

#include "RendererGpuTypes.h"
#include "RendererPipelineRecipes.h"
#include "plana/asset/AssetFormat.h"

namespace plana::render::pipeline_recipes {

std::vector<ShaderRecipe> SceneShaderRecipes() {
    return {
        Stage(
            "BlendPoses",
            "BlendPoses.slang",
            "ComputeMain",
            ShaderStage::Compute,
            "BlendPosesCS",
            &Shaders::BlendPosesCs
        ),
        Stage(
            "DeformMesh",
            "DeformMesh.slang",
            "ComputeMain",
            ShaderStage::Compute,
            "DeformMeshCS",
            &Shaders::DeformMeshCs
        ),
        Stage("SeaMesh", "SeaMesh.slang", "ComputeMain", ShaderStage::Compute, "SeaMeshCS", &Shaders::SeaMeshCs),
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
        Stage(
            "ShadowDepth",
            "ShadowDepth.slang",
            "VertexMainWithCaster",
            ShaderStage::Vertex,
            "ShadowDepthWithCasterVS",
            &Shaders::ShadowWithCasterVs
        ),
        Stage(
            "ShadowDepth",
            "ShadowDepth.slang",
            "FragmentMainWithCaster",
            ShaderStage::Fragment,
            "ShadowDepthWithCasterFS",
            &Shaders::ShadowWithCasterFs
        ),
        Stage("IblBake", "IblBake.slang", "VertexMain", ShaderStage::Vertex, "IblBakeVS", &Shaders::IblBakeVs),
        Stage("IblBake", "IblBake.slang", "FragmentMain", ShaderStage::Fragment, "IblBakeFS", &Shaders::IblBakeFs),
        Stage(
            "SkyAtmosphereTables",
            "SkyAtmosphereTables.slang",
            "VertexMain",
            ShaderStage::Vertex,
            "SkyTablesVS",
            &Shaders::SkyTablesVs
        ),
        Stage(
            "SkyAtmosphereTables",
            "SkyAtmosphereTables.slang",
            "TransmittanceMain",
            ShaderStage::Fragment,
            "SkyTransmittanceFS",
            &Shaders::SkyTransmittanceFs
        ),
        Stage(
            "SkyAtmosphereTables",
            "SkyAtmosphereTables.slang",
            "MultiScatteringMain",
            ShaderStage::Fragment,
            "SkyMultiScatteringFS",
            &Shaders::SkyMultiScatteringFs
        ),
        Stage(
            "SkyAtmosphereTables",
            "SkyAtmosphereTables.slang",
            "SkyTableMain",
            ShaderStage::Fragment,
            "SkyTableFS",
            &Shaders::SkyTableFs
        ),
        Stage(
            "SkyAtmosphereTables",
            "SkyAtmosphereTables.slang",
            "AirTableMain",
            ShaderStage::Fragment,
            "AirTableFS",
            &Shaders::AirTableFs
        ),
        Stage(
            "SkyAtmosphereTables",
            "SkyAtmosphereTables.slang",
            "SkyCubeMain",
            ShaderStage::Fragment,
            "SkyCubeFS",
            &Shaders::SkyCubeFs
        ),
        Stage(
            "SkyAtmosphereTables",
            "SkyAtmosphereTables.slang",
            "CloudNoiseMain",
            ShaderStage::Fragment,
            "CloudNoiseFS",
            &Shaders::CloudNoiseFs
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
        Stage("Skybox", "Skybox.slang", "VertexMain", ShaderStage::Vertex, "SkyboxVS", &Shaders::SkyboxVs),
        Stage("Skybox", "Skybox.slang", "FragmentMain", ShaderStage::Fragment, "SkyboxFS", &Shaders::SkyboxFs),
    };
}

namespace {

void AddShadowPipelines(std::vector<PipelineRecipe>& Out) {
    struct ShadowDraw {
        std::string_view Name;
        rhi::GraphicsPipelineHandle Pipes::* Slot;
        bool DepthClamp;
        bool CasterCharacterMap;
        bool DepthOnly;
    };
    constexpr std::array<ShadowDraw, 8> ShadowDraws{{
        {.Name = "CsmShadowPipeline",
         .Slot = &Pipes::CsmShadowPipeline,
         .DepthClamp = true,
         .CasterCharacterMap = false,
         .DepthOnly = false},
        {.Name = "CsmShadowDepthOnlyPipeline",
         .Slot = &Pipes::CsmShadowDepthOnlyPipeline,
         .DepthClamp = true,
         .CasterCharacterMap = false,
         .DepthOnly = true},
        {.Name = "CsmShadowWithCasterPipeline",
         .Slot = &Pipes::CsmShadowWithCasterPipeline,
         .DepthClamp = true,
         .CasterCharacterMap = true,
         .DepthOnly = false},
        {.Name = "CsmShadowWithCasterDepthOnlyPipeline",
         .Slot = &Pipes::CsmShadowWithCasterDepthOnlyPipeline,
         .DepthClamp = true,
         .CasterCharacterMap = true,
         .DepthOnly = true},
        {.Name = "LocalShadowPipeline",
         .Slot = &Pipes::LocalShadowPipeline,
         .DepthClamp = false,
         .CasterCharacterMap = false,
         .DepthOnly = false},
        {.Name = "LocalShadowDepthOnlyPipeline",
         .Slot = &Pipes::LocalShadowDepthOnlyPipeline,
         .DepthClamp = false,
         .CasterCharacterMap = false,
         .DepthOnly = true},
        {.Name = "LocalShadowWithCasterPipeline",
         .Slot = &Pipes::LocalShadowWithCasterPipeline,
         .DepthClamp = false,
         .CasterCharacterMap = true,
         .DepthOnly = false},
        {.Name = "LocalShadowWithCasterDepthOnlyPipeline",
         .Slot = &Pipes::LocalShadowWithCasterDepthOnlyPipeline,
         .DepthClamp = false,
         .CasterCharacterMap = true,
         .DepthOnly = true},
    }};
    for (const ShadowDraw& Draw : ShadowDraws) {
        Out.push_back(Graphics(Draw.Name, Draw.Slot, [Draw](const Shaders& S) {
            rhi::GraphicsPipelineDescription Description{
                .VertexShader = S.ShadowVs,
                .VertexAttributes = ShadowVertexAttributes(),
                .VertexStrideBytes = sizeof(asset::PbrStaticVertex),
                .DepthAttachmentFormat = rhi::Format::D32Float,
                .DepthTestEnable = true,
                .DepthWriteEnable = true,
                .DepthCompare = rhi::CompareOp::LessOrEqual,
                .Cull = rhi::CullMode::None,
                .DepthClampEnable = Draw.DepthClamp,
                .DepthBiasEnable = true,
                .DepthBiasConstantFactor = 1.25f,
                .DepthBiasSlopeFactor = 1.75f,
                .PushConstantBytes = sizeof(ShadowPushConstants),
                .DebugName = std::string(Draw.Name),
            };
            if (Draw.CasterCharacterMap) {
                Description.ColorAttachmentFormats = {CasterMapFormat};
            }
            if (!Draw.DepthOnly) {
                Description.VertexShader = Draw.CasterCharacterMap ? S.ShadowWithCasterVs : S.ShadowVs;
                Description.FragmentShader = Draw.CasterCharacterMap ? S.ShadowWithCasterFs : S.ShadowFs;
            }
            return Description;
        }));
    }
}

}  // namespace

std::vector<PipelineRecipe> ScenePipelineRecipes() {
    std::vector<PipelineRecipe> Out;

    Out.push_back(Compute("BlendPosesPipeline", &Pipes::BlendPosesPipeline, [](const Shaders& S) {
        return rhi::ComputePipelineDescription{
            .ComputeShader = S.BlendPosesCs,
            .PushConstantBytes = sizeof(BlendPosesPushConstants),
            .DebugName = "BlendPosesPipeline",
        };
    }));
    Out.push_back(Compute("DeformMeshPipeline", &Pipes::DeformMeshPipeline, [](const Shaders& S) {
        return rhi::ComputePipelineDescription{
            .ComputeShader = S.DeformMeshCs,
            .PushConstantBytes = sizeof(DeformPushConstants),
            .DebugName = "DeformMeshPipeline",
        };
    }));
    Out.push_back(Compute("SeaMeshPipeline", &Pipes::SeaMeshPipeline, [](const Shaders& S) {
        return rhi::ComputePipelineDescription{
            .ComputeShader = S.SeaMeshCs,
            .PushConstantBytes = sizeof(SeaMeshPushConstants),
            .DebugName = "SeaMeshPipeline",
        };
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
    AddShadowPipelines(Out);
    Out.push_back(Graphics("IblCubeBakePipeline", &Pipes::IblCubeBakePipeline, [](const Shaders& S) {
        return FullscreenDescription(
            S.IblBakeVs,
            S.IblBakeFs,
            rhi::Format::RGBA16Float,
            sizeof(IblBakePushConstants),
            "IblCubeBakePipeline"
        );
    }));
    Out.push_back(Graphics("SkyTransmittancePipeline", &Pipes::SkyTransmittancePipeline, [](const Shaders& S) {
        return FullscreenDescription(
            S.SkyTablesVs,
            S.SkyTransmittanceFs,
            rhi::Format::RGBA16Float,
            sizeof(SkyAtmospherePushConstants),
            "SkyTransmittancePipeline"
        );
    }));
    Out.push_back(Graphics("SkyMultiScatteringPipeline", &Pipes::SkyMultiScatteringPipeline, [](const Shaders& S) {
        return FullscreenDescription(
            S.SkyTablesVs,
            S.SkyMultiScatteringFs,
            rhi::Format::RGBA16Float,
            sizeof(SkyAtmospherePushConstants),
            "SkyMultiScatteringPipeline"
        );
    }));
    Out.push_back(Graphics("SkyTablePipeline", &Pipes::SkyTablePipeline, [](const Shaders& S) {
        return FullscreenDescription(
            S.SkyTablesVs,
            S.SkyTableFs,
            rhi::Format::RGBA16Float,
            sizeof(SkyAtmospherePushConstants),
            "SkyTablePipeline"
        );
    }));
    Out.push_back(Graphics("AirTablePipeline", &Pipes::AirTablePipeline, [](const Shaders& S) {
        return FullscreenDescription(
            S.SkyTablesVs,
            S.AirTableFs,
            rhi::Format::RGBA16Float,
            sizeof(SkyAtmospherePushConstants),
            "AirTablePipeline"
        );
    }));
    Out.push_back(Graphics("SkyCubePipeline", &Pipes::SkyCubePipeline, [](const Shaders& S) {
        return FullscreenDescription(
            S.SkyTablesVs,
            S.SkyCubeFs,
            rhi::Format::RGBA16Float,
            sizeof(SkyCubePushConstants),
            "SkyCubePipeline"
        );
    }));
    Out.push_back(Graphics("CloudNoisePipeline", &Pipes::CloudNoisePipeline, [](const Shaders& S) {
        return FullscreenDescription(
            S.SkyTablesVs,
            S.CloudNoiseFs,
            rhi::Format::RGBA16Float,
            sizeof(SkyAtmospherePushConstants),
            "CloudNoisePipeline"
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
    Out.push_back(Graphics("HdrSkyboxPipeline", &Pipes::SkyboxPipeline, [](const Shaders& S) {
        return rhi::GraphicsPipelineDescription{
            .VertexShader = S.SkyboxVs,
            .FragmentShader = S.SkyboxFs,
            .ColorAttachmentFormats = {rhi::Format::RGBA16Float, rhi::Format::RG16Float},
            .DepthAttachmentFormat = rhi::Format::D32Float,
            .DepthTestEnable = true,
            .DepthWriteEnable = false,
            .DepthCompare = rhi::CompareOp::LessOrEqual,
            .Cull = rhi::CullMode::None,
            .PushConstantBytes = sizeof(SkyboxPushConstants),
            .DebugName = "HdrSkyboxPipeline",
        };
    }));
    return Out;
}

}  // namespace plana::render::pipeline_recipes
