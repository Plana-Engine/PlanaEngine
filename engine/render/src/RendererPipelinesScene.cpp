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
            "DeformMesh",
            "DeformMesh.slang",
            "ComputeMain",
            ShaderStage::Compute,
            "DeformMeshCS",
            &Shaders::DeformMeshCs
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
        Stage(
            "ShadowTileFill",
            "ShadowTileFill.slang",
            "VertexMain",
            ShaderStage::Vertex,
            "ShadowTileFillVS",
            &Shaders::ShadowTileFillVs
        ),
        Stage(
            "ShadowTileFill",
            "ShadowTileFill.slang",
            "FragmentMain",
            ShaderStage::Fragment,
            "ShadowTileFillFS",
            &Shaders::ShadowTileFillFs
        ),
        Stage(
            "ShadowTileFill",
            "ShadowTileFill.slang",
            "FragmentMainWithCaster",
            ShaderStage::Fragment,
            "ShadowTileFillWithCasterFS",
            &Shaders::ShadowTileFillWithCasterFs
        ),
        Stage("IblBake", "IblBake.slang", "VertexMain", ShaderStage::Vertex, "IblBakeVS", &Shaders::IblBakeVs),
        Stage("IblBake", "IblBake.slang", "FragmentMain", ShaderStage::Fragment, "IblBakeFS", &Shaders::IblBakeFs),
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

std::vector<PipelineRecipe> ScenePipelineRecipes() {
    using rhi::CullMode;
    std::vector<PipelineRecipe> Out;

    Out.push_back(Compute("DeformMeshPipeline", &Pipes::DeformMeshPipeline, [](const Shaders& S) {
        return rhi::ComputePipelineDescription{
            .ComputeShader = S.DeformMeshCs,
            .PushConstantBytes = sizeof(DeformPushConstants),
            .DebugName = "DeformMeshPipeline",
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
    const auto WithCaster = [](const Shaders& S, rhi::GraphicsPipelineDescription Description) {
        Description.VertexShader = S.ShadowWithCasterVs;
        Description.FragmentShader = S.ShadowWithCasterFs;
        Description.ColorAttachmentFormats = {CasterMapFormat};
        return Description;
    };
    Out.push_back(Graphics("CsmShadowWithCasterPipeline", &Pipes::CsmShadowWithCasterPipeline, [=](const Shaders& S) {
        return WithCaster(S, ShadowDepthDescription(S, true, "CsmShadowWithCasterPipeline"));
    }));
    Out.push_back(
        Graphics("LocalShadowWithCasterPipeline", &Pipes::LocalShadowWithCasterPipeline, [=](const Shaders& S) {
            return WithCaster(S, ShadowDepthDescription(S, false, "LocalShadowWithCasterPipeline"));
        })
    );
    const auto TileFillDescription = [](rhi::ShaderHandle Fs, const Shaders& S, const char* DebugName) {
        return rhi::GraphicsPipelineDescription{
            .VertexShader = S.ShadowTileFillVs,
            .FragmentShader = Fs,
            .ColorAttachmentFormats = {},
            .DepthAttachmentFormat = rhi::Format::D32Float,
            .DepthTestEnable = true,
            .DepthWriteEnable = true,
            .DepthCompare = rhi::CompareOp::Always,
            .Cull = CullMode::None,
            .PushConstantBytes = sizeof(ShadowTileFillPushConstants),
            .DebugName = DebugName,
        };
    };
    Out.push_back(Graphics("ShadowTileFillPipeline", &Pipes::ShadowTileFillPipeline, [=](const Shaders& S) {
        return TileFillDescription(S.ShadowTileFillFs, S, "ShadowTileFillPipeline");
    }));
    Out.push_back(
        Graphics("ShadowTileFillWithCasterPipeline", &Pipes::ShadowTileFillWithCasterPipeline, [=](const Shaders& S) {
            rhi::GraphicsPipelineDescription Description =
                TileFillDescription(S.ShadowTileFillWithCasterFs, S, "ShadowTileFillWithCasterPipeline");
            Description.ColorAttachmentFormats = {CasterMapFormat};
            return Description;
        })
    );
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
            .Cull = CullMode::None,
            .PushConstantBytes = sizeof(SkyboxPushConstants),
            .DebugName = "HdrSkyboxPipeline",
        };
    }));
    return Out;
}

}  // namespace plana::render::pipeline_recipes
