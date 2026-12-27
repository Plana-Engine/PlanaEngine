#include <string>
#include <string_view>
#include <vector>

#include "RendererGpuTypes.h"
#include "RendererPipelineRecipes.h"

namespace plana::render::pipeline_recipes {

namespace {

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
    Recipe.Needs = DeviceNeed::RayQuery;
    return Recipe;
}

}  // namespace

std::vector<ShaderRecipe> ParticleShaderRecipes() {
    return {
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
            "SixWayLightMain",
            ShaderStage::Compute,
            "ParticleSixWayLightCS",
            &Shaders::ParticleSixWayLightCs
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
        Stage(
            "ParticleRefraction",
            "ParticleRefraction.slang",
            "VertexMain",
            ShaderStage::Vertex,
            "ParticleRefractionVS",
            &Shaders::ParticleRefractionVs
        ),
        Stage(
            "ParticleRefraction",
            "ParticleRefraction.slang",
            "FragmentMain",
            ShaderStage::Fragment,
            "ParticleRefractionFS",
            &Shaders::ParticleRefractionFs
        ),
    };
}

std::vector<ShaderRecipe> EffectsShaderRecipes() {
    return {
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
            "WaterRipples",
            "WaterRipples.slang",
            "VertexMain",
            ShaderStage::Vertex,
            "WaterRipplesVS",
            &Shaders::WaterRipplesVs
        ),
        Stage(
            "WaterRipples",
            "WaterRipples.slang",
            "FragmentMain",
            ShaderStage::Fragment,
            "WaterRipplesFS",
            &Shaders::WaterRipplesFs
        ),
        Stage(
            "Precipitation",
            "Precipitation.slang",
            "VertexMain",
            ShaderStage::Vertex,
            "PrecipitationVS",
            &Shaders::PrecipitationVs
        ),
        Stage(
            "Precipitation",
            "Precipitation.slang",
            "FragmentMain",
            ShaderStage::Fragment,
            "PrecipitationFS",
            &Shaders::PrecipitationFs
        ),
        RayQueryStage(
            "ProbeGiTrace",
            "ProbeGiTrace.slang",
            "TraceMain",
            ShaderStage::Compute,
            "GiTraceCS",
            &Shaders::GiTraceCs
        ),
        RayQueryStage(
            "ProbeGiUpdate",
            "ProbeGiUpdate.slang",
            "BlendIrradianceMain",
            ShaderStage::Compute,
            "GiIrradianceBlendCS",
            &Shaders::GiIrradianceBlendCs
        ),
        RayQueryStage(
            "ProbeGiUpdate",
            "ProbeGiUpdate.slang",
            "BlendDistanceMain",
            ShaderStage::Compute,
            "GiDistanceBlendCS",
            &Shaders::GiDistanceBlendCs
        ),
        RayQueryStage(
            "ProbeGiUpdate",
            "ProbeGiUpdate.slang",
            "RelocateMain",
            ShaderStage::Compute,
            "GiRelocateCS",
            &Shaders::GiRelocateCs
        ),
        Stage(
            "ProbeGiAtlas",
            "ProbeGiAtlas.slang",
            "VertexMain",
            ShaderStage::Vertex,
            "GiAtlasVS",
            &Shaders::GiAtlasVs
        ),
        Stage(
            "ProbeGiAtlas",
            "ProbeGiAtlas.slang",
            "IrradianceMain",
            ShaderStage::Fragment,
            "GiIrradianceAtlasFS",
            &Shaders::GiIrradianceAtlasFs
        ),
        Stage(
            "ProbeGiAtlas",
            "ProbeGiAtlas.slang",
            "DistanceMain",
            ShaderStage::Fragment,
            "GiDistanceAtlasFS",
            &Shaders::GiDistanceAtlasFs
        ),
    };
}

std::vector<PipelineRecipe> EffectsPipelineRecipes() {
    std::vector<PipelineRecipe> Out;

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
    Out.push_back(Compute("ParticleSixWayLightPipeline", &Pipes::ParticleSixWayLightPipeline, [](const Shaders& S) {
        return rhi::ComputePipelineDescription{
            .ComputeShader = S.ParticleSixWayLightCs,
            .PushConstantBytes = sizeof(ParticleSimulatePushConstants),
            .DebugName = "ParticleSixWayLightPipeline",
        };
    }));
    Out.push_back(Compute("ParticleRunRangesPipeline", &Pipes::ParticleRunRangesPipeline, [](const Shaders& S) {
        return rhi::ComputePipelineDescription{
            .ComputeShader = S.ParticleRunRangesCs,
            .PushConstantBytes = sizeof(ParticleSimulatePushConstants),
            .DebugName = "ParticleRunRangesPipeline",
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
    Out.push_back(Graphics("ParticlePipeline", &Pipes::ParticlePipeline, [](const Shaders& S) {
        rhi::GraphicsPipelineDescription Description = FullscreenDescription(
            S.ParticleVs,
            S.ParticleFs,
            rhi::Format::RGBA16Float,
            sizeof(ParticlePushConstants),
            "ParticlePipeline"
        );
        Description.ColorAttachmentFormats.push_back(rhi::Format::R8Unorm);
        Description.ColorAttachmentFormats.push_back(rhi::Format::RG16Float);
        Description.TransmittanceBlendEnable = true;
        return Description;
    }));
    Out.push_back(Graphics("WaterRipplesPipeline", &Pipes::WaterRipplesPipeline, [](const Shaders& S) {
        return FullscreenDescription(
            S.WaterRipplesVs,
            S.WaterRipplesFs,
            WaterRippleFormat,
            sizeof(WaterRipplesPushConstants),
            "WaterRipplesPipeline"
        );
    }));
    Out.push_back(Graphics("PrecipitationPipeline", &Pipes::PrecipitationPipeline, [](const Shaders& S) {
        rhi::GraphicsPipelineDescription Description = FullscreenDescription(
            S.PrecipitationVs,
            S.PrecipitationFs,
            rhi::Format::RGBA16Float,
            sizeof(PrecipitationPushConstants),
            "PrecipitationPipeline"
        );
        Description.ColorAttachmentFormats.push_back(rhi::Format::R8Unorm);
        Description.TransmittanceBlendEnable = true;
        return Description;
    }));
    Out.push_back(Graphics("ParticleRefractionPipeline", &Pipes::ParticleRefractionPipeline, [](const Shaders& S) {
        return FullscreenDescription(
            S.ParticleRefractionVs,
            S.ParticleRefractionFs,
            rhi::Format::RGBA16Float,
            sizeof(ParticleRefractionPushConstants),
            "ParticleRefractionPipeline"
        );
    }));
    Out.push_back(RayQueryCompute("GiTracePipeline", &Pipes::GiTracePipeline, &Shaders::GiTraceCs));
    Out.push_back(
        RayQueryCompute("GiIrradianceBlendPipeline", &Pipes::GiIrradianceBlendPipeline, &Shaders::GiIrradianceBlendCs)
    );
    Out.push_back(
        RayQueryCompute("GiDistanceBlendPipeline", &Pipes::GiDistanceBlendPipeline, &Shaders::GiDistanceBlendCs)
    );
    Out.push_back(RayQueryCompute("GiRelocatePipeline", &Pipes::GiRelocatePipeline, &Shaders::GiRelocateCs));
    Out.push_back(Graphics("GiIrradianceAtlasPipeline", &Pipes::GiIrradianceAtlasPipeline, [](const Shaders& S) {
        return FullscreenDescription(
            S.GiAtlasVs,
            S.GiIrradianceAtlasFs,
            GiIrradianceAtlasFormat,
            sizeof(GiPushConstants),
            "GiIrradianceAtlasPipeline"
        );
    }));
    Out.push_back(Graphics("GiDistanceAtlasPipeline", &Pipes::GiDistanceAtlasPipeline, [](const Shaders& S) {
        return FullscreenDescription(
            S.GiAtlasVs,
            S.GiDistanceAtlasFs,
            GiDistanceAtlasFormat,
            sizeof(GiPushConstants),
            "GiDistanceAtlasPipeline"
        );
    }));
    return Out;
}

}  // namespace plana::render::pipeline_recipes
