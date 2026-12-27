#include <string>
#include <string_view>
#include <vector>

#include "RendererGpuTypes.h"
#include "RendererPipelineRecipes.h"

namespace plana::render::pipeline_recipes {

std::vector<ShaderRecipe> PostProcessShaderRecipes() {
    return {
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
        RayQueryStage(
            "ScreenReflectionRays",
            "ScreenReflectionRays.slang",
            "TraceWithRaysMain",
            ShaderStage::Fragment,
            "ScreenReflectionTraceWithRaysFS",
            &Shaders::ScreenReflectionTraceWithRaysFs
        ),
        Stage(
            "ScreenReflections",
            "ScreenReflections.slang",
            "ResolveMain",
            ShaderStage::Fragment,
            "ScreenReflectionResolveFS",
            &Shaders::ScreenReflectionResolveFs
        ),
        Stage(
            "ScreenReflections",
            "ScreenReflections.slang",
            "ResolveRaysMain",
            ShaderStage::Fragment,
            "ScreenReflectionResolveRaysFS",
            &Shaders::ScreenReflectionResolveRaysFs
        ),
        RayQueryStage(
            "SunVisibility",
            "SunVisibility.slang",
            "VertexMain",
            ShaderStage::Vertex,
            "SunVisibilityVS",
            &Shaders::SunVisibilityVs
        ),
        RayQueryStage(
            "SunVisibility",
            "SunVisibility.slang",
            "TraceMain",
            ShaderStage::Fragment,
            "SunVisibilityTraceFS",
            &Shaders::SunVisibilityTraceFs
        ),
        RayQueryStage(
            "SunVisibility",
            "SunVisibility.slang",
            "FilterMain",
            ShaderStage::Fragment,
            "SunVisibilityFilterFS",
            &Shaders::SunVisibilityFilterFs
        ),
        RayQueryStage(
            "RectLightVisibility",
            "RectLightVisibility.slang",
            "VertexMain",
            ShaderStage::Vertex,
            "RectLightVisibilityVS",
            &Shaders::RectLightVisibilityVs
        ),
        RayQueryStage(
            "RectLightVisibility",
            "RectLightVisibility.slang",
            "TraceMain",
            ShaderStage::Fragment,
            "RectLightVisibilityTraceFS",
            &Shaders::RectLightVisibilityTraceFs
        ),
        RayQueryStage(
            "RectLightVisibility",
            "RectLightVisibility.slang",
            "FilterMain",
            ShaderStage::Fragment,
            "RectLightVisibilityFilterFS",
            &Shaders::RectLightVisibilityFilterFs
        ),
        Stage("GiLookup", "GiLookup.slang", "VertexMain", ShaderStage::Vertex, "GiLookupVS", &Shaders::GiLookupVs),
        Stage("GiLookup", "GiLookup.slang", "LookupMain", ShaderStage::Fragment, "GiLookupFS", &Shaders::GiLookupFs),
        Stage(
            "ScreenReflections",
            "ScreenReflections.slang",
            "CopyDepthMain",
            ShaderStage::Fragment,
            "ReflectionDepthCopyFS",
            &Shaders::ReflectionDepthCopyFs
        ),
        Stage("Bloom", "Bloom.slang", "VertexMain", ShaderStage::Vertex, "BloomVS", &Shaders::BloomVs),
        Stage("Bloom", "Bloom.slang", "FragmentMain", ShaderStage::Fragment, "BloomFS", &Shaders::BloomFs),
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
            "LocalExposure",
            "LocalExposure.slang",
            "BuildLuminanceGrid",
            ShaderStage::Compute,
            "LocalExposureBuildCS",
            &Shaders::LocalExposureBuildCs
        ),
        Stage(
            "LocalExposure",
            "LocalExposure.slang",
            "ResolveOffsets",
            ShaderStage::Compute,
            "LocalExposureResolveCS",
            &Shaders::LocalExposureResolveCs
        ),
        Stage("TaaResolve", "TaaResolve.slang", "VertexMain", ShaderStage::Vertex, "TaaResolveVS", &Shaders::TaaVs),
        Stage("TaaResolve", "TaaResolve.slang", "FragmentMain", ShaderStage::Fragment, "TaaResolveFS", &Shaders::TaaFs),
    };
}

std::vector<ShaderRecipe> DisplayShaderRecipes() {
    return {
        Stage("ToneMap", "ToneMap.slang", "VertexMain", ShaderStage::Vertex, "ToneMapVS", &Shaders::ToneMapVs),
        Stage("ToneMap", "ToneMap.slang", "FragmentMain", ShaderStage::Fragment, "ToneMapFS", &Shaders::ToneMapFs),
        Stage("Fxaa", "Fxaa.slang", "VertexMain", ShaderStage::Vertex, "FxaaVS", &Shaders::FxaaVs),
        Stage("Fxaa", "Fxaa.slang", "FragmentMain", ShaderStage::Fragment, "FxaaFS", &Shaders::FxaaFs),
        Stage(
            "DisplayOutput",
            "DisplayOutput.slang",
            "VertexMain",
            ShaderStage::Vertex,
            "DisplayOutputVS",
            &Shaders::DisplayOutputVs
        ),
        Stage(
            "DisplayOutput",
            "DisplayOutput.slang",
            "FragmentMain",
            ShaderStage::Fragment,
            "DisplayOutputFS",
            &Shaders::DisplayOutputFs
        ),
    };
}

static void AppendScreenReflectionRecipes(std::vector<PipelineRecipe>& Out) {
    Out.push_back(
        Graphics("ScreenReflectionTracePipeline", &Pipes::ScreenReflectionTracePipeline, [](const Shaders& S) {
            rhi::GraphicsPipelineDescription Description = FullscreenDescription(
                S.ScreenReflectionVs,
                S.ScreenReflectionTraceFs,
                ScreenReflectionFormat,
                sizeof(ScreenReflectionPushConstants),
                "ScreenReflectionTracePipeline"
            );
            Description.ColorAttachmentFormats.push_back(ScreenReflectionHitDistanceFormat);
            return Description;
        })
    );
    Out.push_back(Graphics(
        "ScreenReflectionTraceWithRaysPipeline",
        &Pipes::ScreenReflectionTraceWithRaysPipeline,
        [](const Shaders& S) {
            rhi::GraphicsPipelineDescription Description = FullscreenDescription(
                S.ScreenReflectionVs,
                S.ScreenReflectionTraceWithRaysFs,
                ScreenReflectionFormat,
                sizeof(ScreenReflectionPushConstants),
                "ScreenReflectionTraceWithRaysPipeline"
            );
            Description.ColorAttachmentFormats.push_back(ScreenReflectionHitDistanceFormat);
            return Description;
        }
    ));
    Out.back().Needs = DeviceNeed::RayQuery;
    Out.push_back(Graphics("DepthCopyPipeline", &Pipes::DepthCopyPipeline, [](const Shaders& S) {
        rhi::GraphicsPipelineDescription Description = FullscreenDescription(
            S.ScreenReflectionVs,
            S.ReflectionDepthCopyFs,
            ScreenReflectionFormat,
            sizeof(ScreenReflectionPushConstants),
            "DepthCopyPipeline"
        );
        Description.ColorAttachmentFormats = {};
        Description.DepthAttachmentFormat = rhi::Format::D32Float;
        Description.DepthTestEnable = true;
        Description.DepthWriteEnable = true;
        Description.DepthCompare = rhi::CompareOp::Always;
        return Description;
    }));
    Out.push_back(
        Graphics("ScreenReflectionResolvePipeline", &Pipes::ScreenReflectionResolvePipeline, [](const Shaders& S) {
            rhi::GraphicsPipelineDescription Description = FullscreenDescription(
                S.ScreenReflectionVs,
                S.ScreenReflectionResolveFs,
                ScreenReflectionFormat,
                sizeof(ScreenReflectionPushConstants),
                "ScreenReflectionResolvePipeline"
            );
            Description.ColorAttachmentFormats.push_back(ScreenReflectionFormat);
            return Description;
        })
    );
    Out.push_back(Graphics(
        "ScreenReflectionResolveRaysPipeline",
        &Pipes::ScreenReflectionResolveRaysPipeline,
        [](const Shaders& S) {
            rhi::GraphicsPipelineDescription Description = FullscreenDescription(
                S.ScreenReflectionVs,
                S.ScreenReflectionResolveRaysFs,
                ScreenReflectionFormat,
                sizeof(ScreenReflectionPushConstants),
                "ScreenReflectionResolveRaysPipeline"
            );
            Description.ColorAttachmentFormats.push_back(ScreenReflectionFormat);
            return Description;
        }
    ));
}

// Screen passes that trace the scene for the shadows of the sun and of the largest area lights.
static void AppendRayVisibilityRecipes(std::vector<PipelineRecipe>& Out) {
    Out.push_back(Graphics("SunVisibilityTracePipeline", &Pipes::SunVisibilityTracePipeline, [](const Shaders& S) {
        return FullscreenDescription(
            S.SunVisibilityVs,
            S.SunVisibilityTraceFs,
            rhi::Format::RG8Unorm,
            sizeof(SunVisibilityPushConstants),
            "SunVisibilityTracePipeline"
        );
    }));
    Out.back().Needs = DeviceNeed::RayQuery;
    Out.push_back(Graphics("SunVisibilityFilterPipeline", &Pipes::SunVisibilityFilterPipeline, [](const Shaders& S) {
        return FullscreenDescription(
            S.SunVisibilityVs,
            S.SunVisibilityFilterFs,
            rhi::Format::R8Unorm,
            sizeof(SunVisibilityPushConstants),
            "SunVisibilityFilterPipeline"
        );
    }));
    Out.back().Needs = DeviceNeed::RayQuery;
    Out.push_back(
        Graphics("RectLightVisibilityTracePipeline", &Pipes::RectLightVisibilityTracePipeline, [](const Shaders& S) {
            rhi::GraphicsPipelineDescription Description = FullscreenDescription(
                S.RectLightVisibilityVs,
                S.RectLightVisibilityTraceFs,
                rhi::Format::RGBA8Unorm,
                sizeof(RectLightVisibilityPushConstants),
                "RectLightVisibilityTracePipeline"
            );
            Description.ColorAttachmentFormats.push_back(rhi::Format::RGBA8Unorm);
            return Description;
        })
    );
    Out.back().Needs = DeviceNeed::RayQuery;
    Out.push_back(
        Graphics("RectLightVisibilityFilterPipeline", &Pipes::RectLightVisibilityFilterPipeline, [](const Shaders& S) {
            rhi::GraphicsPipelineDescription Description = FullscreenDescription(
                S.RectLightVisibilityVs,
                S.RectLightVisibilityFilterFs,
                rhi::Format::RGBA8Unorm,
                sizeof(RectLightVisibilityPushConstants),
                "RectLightVisibilityFilterPipeline"
            );
            Description.ColorAttachmentFormats.push_back(rhi::Format::RGBA8Unorm);
            return Description;
        })
    );
    Out.back().Needs = DeviceNeed::RayQuery;
}

std::vector<PipelineRecipe> PostProcessPipelineRecipes() {
    std::vector<PipelineRecipe> Out;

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
    Out.push_back(Compute("LocalExposureBuildPipeline", &Pipes::LocalExposureBuildPipeline, [](const Shaders& S) {
        return rhi::ComputePipelineDescription{
            .ComputeShader = S.LocalExposureBuildCs,
            .PushConstantBytes = sizeof(LocalExposurePushConstants),
            .DebugName = "LocalExposureBuildPipeline",
        };
    }));
    Out.push_back(Compute("LocalExposureResolvePipeline", &Pipes::LocalExposureResolvePipeline, [](const Shaders& S) {
        return rhi::ComputePipelineDescription{
            .ComputeShader = S.LocalExposureResolveCs,
            .PushConstantBytes = sizeof(LocalExposurePushConstants),
            .DebugName = "LocalExposureResolvePipeline",
        };
    }));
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
    Out.push_back(Graphics("ScreenOcclusionPipeline", &Pipes::ScreenOcclusionPipeline, [](const Shaders& S) {
        return FullscreenDescription(
            S.ScreenOcclusionVs,
            S.ScreenOcclusionFs,
            rhi::Format::RG16Float,
            sizeof(ScreenOcclusionPushConstants),
            "ScreenOcclusionPipeline"
        );
    }));
    Out.push_back(
        Graphics("ScreenOcclusionDenoisePipeline", &Pipes::ScreenOcclusionDenoisePipeline, [](const Shaders& S) {
            return FullscreenDescription(
                S.ScreenOcclusionVs,
                S.ScreenOcclusionDenoiseFs,
                rhi::Format::RG16Float,
                sizeof(ScreenOcclusionPushConstants),
                "ScreenOcclusionDenoisePipeline"
            );
        })
    );
    AppendScreenReflectionRecipes(Out);
    AppendRayVisibilityRecipes(Out);
    Out.push_back(Graphics("GiLookupPipeline", &Pipes::GiLookupPipeline, [](const Shaders& S) {
        return FullscreenDescription(
            S.GiLookupVs,
            S.GiLookupFs,
            rhi::Format::RGBA16Float,
            sizeof(GiLookupPushConstants),
            "GiLookupPipeline"
        );
    }));
    Out.push_back(Graphics("DualKawaseBloomPipeline", &Pipes::BloomPipeline, [](const Shaders& S) {
        return FullscreenDescription(
            S.BloomVs,
            S.BloomFs,
            rhi::Format::RGBA16Float,
            sizeof(BloomPushConstants),
            "DualKawaseBloomPipeline"
        );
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
            rhi::Format::RGBA16Float,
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
    Out.push_back(Graphics("DisplayOutputPipeline", &Pipes::DisplayOutputPipeline, [](const Shaders& S) {
        return FullscreenDescription(
            S.DisplayOutputVs,
            S.DisplayOutputFs,
            rhi::Format::RGBA8Unorm,
            sizeof(DisplayOutputPushConstants),
            "DisplayOutputPipeline"
        );
    }));
    return Out;
}

}  // namespace plana::render::pipeline_recipes
