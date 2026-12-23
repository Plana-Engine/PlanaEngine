#include "RendererState.h"

namespace plana::render {

namespace {

constexpr std::array<const char*, ScreenReflectionTargetCount> ScreenReflectionTargetNames{
    "ScreenReflectionTraced",
    "ScreenReflectionHitDistance",
    "ScreenReflectionAccumulatedEven",
    "ScreenReflectionAccumulatedOdd",
    "ScreenReflectionRecentEven",
    "ScreenReflectionRecentOdd",
};

}  // namespace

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
        std::ranges::all_of(Targets.ScreenReflection, &GraphTexture::IsValid)) {
        return true;
    }
    DestroyScreenReflectionTargets();
    for (u32 Index = 0; Index < ScreenReflectionTargetCount; ++Index) {
        const bool Created = Targets.ScreenReflection[Index].Create(
            RhiDevice,
            rhi::TextureDescription{
                .Width = Width,
                .Height = Height,
                .PixelFormat =
                    Index == ReflectionHitDistanceIndex ? ScreenReflectionHitDistanceFormat : ScreenReflectionFormat,
                .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
                .DebugName = ScreenReflectionTargetNames[Index],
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
    Targets.ScreenReflectionAccumulatedFrame.reset();
}

void Renderer::ImplState::AddLightVisibilityPasses(const FrameState& F) {
    if (!F.RunLightVisibility || !RayScene.Active) {
        return;
    }
    ScreenReflectionPushConstants Visibility{};
    Visibility.GlobalsBindless = FrameBuffers.GlobalsBindless[F.RingSlot];
    Visibility.NoiseFrame = static_cast<u32>(TemporalFrame() % 64ULL);
    Visibility.OutputInverseResolution =
        core::Vec2{1.0f / static_cast<f32>(std::max(1u, F.ViewW)), 1.0f / static_cast<f32>(std::max(1u, F.ViewH))};
    Visibility.DepthInverseResolution = Visibility.OutputInverseResolution;
    Visibility.NearPlane = F.Camera.NearPlane;
    Visibility.FarPlane = F.Camera.FarPlane;
    const ViewShape View = F.Camera.ComputeViewShape();
    Visibility.HalfSlopeX = View.HalfSlope.x;
    Visibility.HalfSlopeY = View.HalfSlope.y;
    Visibility.HalfOffsetX = View.HalfOffset.x;
    Visibility.HalfOffsetY = View.HalfOffset.y;
    Visibility.Orthographic = F.Camera.Orthographic ? 1u : 0u;
    Visibility.JitterNdc = F.ScreenJitterNdc;
    Graph.AddPass(
        "LightVisibilityPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Visibility.DepthBindless = Builder.ReadTexture(*F.PrepassDepth);
            ReadRayHitGeometry(F, Builder);
            Builder.WriteOverColor(Targets.TracedLightVisibility);
            return Visibility;
        },
        [this, W = F.ViewW, H = F.ViewH](rhi::CommandList& PassCommand, const ScreenReflectionPushConstants& Push) {
            PassCommand.SetFullscreenViewport(W, H);
            PassCommand.BindGraphicsPipeline(Pipelines.LightVisibilityPipeline);
            PassCommand.PushConstants(Pipelines.LightVisibilityPipeline, &Push, sizeof(Push), 0);
            PassCommand.Draw(3, 1, 0, 0);
            ++LastStats.DrawCalls;
        }
    );
    Graph.AddPass(
        "LightVisibilityFilterPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Visibility.DepthBindless = Builder.ReadTexture(*F.PrepassDepth);
            Visibility.SourceBindless = Builder.ReadTexture(Targets.TracedLightVisibility);
            Builder.WriteOverColor(Targets.LightVisibility);
            return Visibility;
        },
        [this, W = F.ViewW, H = F.ViewH](rhi::CommandList& PassCommand, const ScreenReflectionPushConstants& Push) {
            PassCommand.SetFullscreenViewport(W, H);
            PassCommand.BindGraphicsPipeline(Pipelines.LightVisibilityFilterPipeline);
            PassCommand.PushConstants(Pipelines.LightVisibilityFilterPipeline, &Push, sizeof(Push), 0);
            PassCommand.Draw(3, 1, 0, 0);
            ++LastStats.DrawCalls;
        }
    );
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
    const bool HasAccumulated =
        RenderedFrames > 0u && Targets.ScreenReflectionAccumulatedFrame == std::optional{RenderedFrames - 1u};
    Targets.ScreenReflectionAccumulatedFrame = RenderedFrames;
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

    const rhi::GraphicsPipelineHandle TracePipeline =
        RayScene.Active ? Pipelines.ScreenReflectionTraceWithRaysPipeline : Pipelines.ScreenReflectionTracePipeline;
    Graph.AddPass(
        "ScreenReflectionTracePass",
        [&](RenderGraph::PassBuilder& Builder) {
            ScreenReflectionPushConstants Push = Shared;
            Push.DepthBindless = Builder.ReadTexture(*F.PrepassDepth);
            Push.NormalRoughnessBindless = Builder.ReadTexture(Targets.PrepassNormalRoughness);
            Push.HistoryBindless = Builder.ReadTexture(Targets.TaaHistory[PreviousIndex]);
            if (RayScene.Active) {
                ReadRayHitGeometry(F, Builder);
            }
            Builder.WriteOverColor(Targets.ScreenReflection[TracedReflectionIndex]);
            Builder.WriteOverColor(Targets.ScreenReflection[ReflectionHitDistanceIndex]);
            return Push;
        },
        [this,
         OutputW,
         OutputH,
         TracePipeline](rhi::CommandList& PassCommand, const ScreenReflectionPushConstants& Push) {
            PassCommand.SetFullscreenViewport(OutputW, OutputH);
            PassCommand.BindGraphicsPipeline(TracePipeline);
            PassCommand.PushConstants(TracePipeline, &Push, sizeof(Push), 0);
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
            Push.SourceBindless = Builder.ReadTexture(Targets.ScreenReflection[TracedReflectionIndex]);
            Push.HitDistanceBindless = Builder.ReadTexture(Targets.ScreenReflection[ReflectionHitDistanceIndex]);
            Push.HistoryBindless = rhi::Device::InvalidBindlessIndex;
            if (HasAccumulated) {
                Push.HistoryBindless =
                    Builder.ReadTexture(Targets.ScreenReflection[AccumulatedReflectionIndex(RenderedFrames + 1u)]);
                Push.RecentBindless =
                    Builder.ReadTexture(Targets.ScreenReflection[RecentReflectionIndex(RenderedFrames + 1u)]);
            }
            Builder.WriteOverColor(Targets.ScreenReflection[AccumulatedReflectionIndex(RenderedFrames)]);
            Builder.WriteOverColor(Targets.ScreenReflection[RecentReflectionIndex(RenderedFrames)]);
            return Push;
        },
        [this, OutputW, OutputH](rhi::CommandList& PassCommand, const ScreenReflectionPushConstants& Push) {
            PassCommand.SetFullscreenViewport(OutputW, OutputH);
            PassCommand.BindGraphicsPipeline(Pipelines.ScreenReflectionResolvePipeline);
            PassCommand.PushConstants(Pipelines.ScreenReflectionResolvePipeline, &Push, sizeof(Push), 0);
            PassCommand.Draw(3, 1, 0, 0);
            ++LastStats.DrawCalls;
        }
    );
}

}  // namespace plana::render
