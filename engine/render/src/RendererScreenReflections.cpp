#include "RendererState.h"

namespace plana::render {

PrepassPipelineSet Renderer::ImplState::SelectPrepassPipelines(const FrameState& F) const {
    if (F.RunScreenReflections) {
        return PrepassPipelineSet{
            .SingleSided = Pipelines.PrepassNormalRoughnessSingleSidedPipeline,
            .DoubleSided = Pipelines.PrepassNormalRoughnessDoubleSidedPipeline,
            .HairStencil = Pipelines.PrepassNormalRoughnessHairStencilPipeline,
        };
    }
    return PrepassPipelineSet{
        .SingleSided = Pipelines.PrepassSingleSidedPipeline,
        .DoubleSided = Pipelines.PrepassDoubleSidedPipeline,
        .HairStencil = Pipelines.PrepassHairStencilPipeline,
    };
}

bool Renderer::ImplState::EnsureScreenReflectionTargets(u32 Width, u32 Height) {
    Width = std::max(1u, Width);
    Height = std::max(1u, Height);
    if (Targets.ScreenReflectionWidth == Width && Targets.ScreenReflectionHeight == Height &&
        Targets.ScreenReflection[0].IsValid() && Targets.ScreenReflection[1].IsValid()) {
        return true;
    }
    DestroyScreenReflectionTargets();
    for (u32 Index = 0; Index < 2u; ++Index) {
        const bool Created = Targets.ScreenReflection[Index].Create(
            RhiDevice,
            rhi::TextureDescription{
                .Width = Width,
                .Height = Height,
                .PixelFormat = ScreenReflectionFormat,
                .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
                .DebugName = (Index == 0u) ? "ScreenReflectionRawTarget" : "ScreenReflectionTarget",
            },
            LinearClampSampler
        );
        if (!Created) {
            DestroyScreenReflectionTargets();
            return false;
        }
    }
    Targets.ScreenReflectionWidth = Width;
    Targets.ScreenReflectionHeight = Height;
    return true;
}

void Renderer::ImplState::DestroyScreenReflectionTargets() {
    for (GraphTexture& Target : Targets.ScreenReflection) {
        Target.Destroy(RhiDevice);
    }
    Targets.ScreenReflectionWidth = 0;
    Targets.ScreenReflectionHeight = 0;
}

void Renderer::ImplState::AddScreenReflectionPasses(FrameState& F) {
    if (!F.RunScreenReflections) {
        return;
    }
    const RenderScreenReflectionSettings& ReflectionConfig = ActiveScene.PostProcess.ScreenReflections;
    const ScreenReflectionTraceShape Shape = ScreenReflectionTraceShapeFor(ReflectionConfig.Quality);
    const u32 OutputW = Targets.ScreenReflectionWidth;
    const u32 OutputH = Targets.ScreenReflectionHeight;
    const CameraData& Camera = F.Camera;

    const u32 PreviousIndex = 1u - static_cast<u32>(RenderedFrames % 2ULL);
    LastStats.ScreenReflectionsRendered = true;

    ScreenReflectionPushConstants Shared{};
    Shared.GlobalsBindless = FrameBuffers.GlobalsBindless[F.RingSlot];
    Shared.StepCount = Shape.StepCount;
    Shared.NoiseFrame = static_cast<u32>(TemporalFrame() % 64ULL);
    Shared.MaxRoughness = std::clamp(ReflectionConfig.MaxRoughness, 0.0f, 1.0f);
    Shared.DepthInverseResolution =
        core::Vec2{1.0f / static_cast<f32>(std::max(1u, F.ViewW)), 1.0f / static_cast<f32>(std::max(1u, F.ViewH))};
    Shared.OutputInverseResolution =
        core::Vec2{1.0f / static_cast<f32>(std::max(1u, OutputW)), 1.0f / static_cast<f32>(std::max(1u, OutputH))};
    Shared.NearPlane = Camera.NearPlane;
    Shared.FarPlane = Camera.FarPlane;
    const ViewShape View = Camera.ComputeViewShape();
    Shared.HalfSlopeX = View.HalfSlope.x;
    Shared.HalfSlopeY = View.HalfSlope.y;
    Shared.HalfOffsetX = View.HalfOffset.x;
    Shared.HalfOffsetY = View.HalfOffset.y;
    Shared.Orthographic = Camera.Orthographic ? 1u : 0u;
    Shared.MaxDistanceM = std::max(ReflectionConfig.MaxDistanceM, 0.0f);
    Shared.ThicknessM = std::max(ReflectionConfig.ThicknessM, 0.0f);
    Shared.JitterNdc = F.ScreenJitterNdc;
    Shared.CameraOriginDelta = core::Vec4{
        static_cast<f32>(Camera.WorldOrigin.X - CameraHistory.PreviousCameraOrigin.X),
        static_cast<f32>(Camera.WorldOrigin.Y - CameraHistory.PreviousCameraOrigin.Y),
        static_cast<f32>(Camera.WorldOrigin.Z - CameraHistory.PreviousCameraOrigin.Z),
        0.0f,
    };
    const RenderAdvancedSettings& Advanced = ActiveScene.PostProcess.Advanced;
    Shared.RefineStepCount = std::min(Advanced.ScreenReflectionRefineSteps, 16u);
    Shared.ScreenEdgeFade = std::max(Advanced.ScreenReflectionEdgeFadeFraction, 0.001f);
    Shared.ThicknessPerM = Advanced.ScreenReflectionThicknessPerM;

    Graph.AddPass(
        "ScreenReflectionTracePass",
        [&](RenderGraph::PassBuilder& Builder) {
            ScreenReflectionPushConstants Push = Shared;
            Push.DepthBindless = Builder.ReadTexture(*F.PrepassDepth);
            Push.NormalRoughnessBindless = Builder.ReadTexture(Targets.PrepassNormalRoughness);
            Push.HistoryBindless = Builder.ReadTexture(Targets.TaaHistory[PreviousIndex]);
            Builder.ReadBuffer(F.RenderGraphGlobals, rhi::ResourceState::ShaderRead);
            Builder.WriteColor(Targets.ScreenReflection[0], false);
            return Push;
        },
        [this, OutputW, OutputH](rhi::CommandList& PassCommand, const ScreenReflectionPushConstants& Push) {
            PassCommand.SetViewportAndScissor(OutputW, OutputH, false);
            PassCommand.BindGraphicsPipeline(Pipelines.ScreenReflectionTracePipeline);
            PassCommand.PushConstants(Pipelines.ScreenReflectionTracePipeline, &Push, sizeof(Push), 0);
            PassCommand.Draw(3, 1, 0, 0);
            ++LastStats.DrawCalls;
        }
    );
    Graph.AddPass(
        "ScreenReflectionResolvePass",
        [&](RenderGraph::PassBuilder& Builder) {
            ScreenReflectionPushConstants Push = Shared;
            Push.DepthBindless = Builder.ReadTexture(*F.PrepassDepth);
            Push.NormalRoughnessBindless = Builder.ReadTexture(Targets.PrepassNormalRoughness);
            Push.SourceBindless = Builder.ReadTexture(Targets.ScreenReflection[0]);
            Builder.WriteColor(Targets.ScreenReflection[1], false);
            return Push;
        },
        [this, OutputW, OutputH](rhi::CommandList& PassCommand, const ScreenReflectionPushConstants& Push) {
            PassCommand.SetViewportAndScissor(OutputW, OutputH, false);
            PassCommand.BindGraphicsPipeline(Pipelines.ScreenReflectionResolvePipeline);
            PassCommand.PushConstants(Pipelines.ScreenReflectionResolvePipeline, &Push, sizeof(Push), 0);
            PassCommand.Draw(3, 1, 0, 0);
            ++LastStats.DrawCalls;
        }
    );
}

}  // namespace plana::render
