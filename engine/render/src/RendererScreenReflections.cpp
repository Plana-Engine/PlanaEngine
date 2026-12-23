#include <ranges>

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
    if (F.NeedsNormalRoughness()) {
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

bool Renderer::ImplState::EnsureScreenReflectionTargets(core::UVec2 ViewSize) {
    const u32 Divisor =
        ScreenReflectionTraceShapeFor(ActiveScene.PostProcess.ScreenReflections.Quality).ResolutionDivisor;
    const u32 Width = std::max(1u, ViewSize.x / Divisor);
    const u32 Height = std::max(1u, ViewSize.y / Divisor);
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

ScreenReflectionPushConstants Renderer::ImplState::MakeScreenReflectionSettings(const FrameState& F) const {
    const RenderScreenReflectionSettings& ReflectionConfig = ActiveScene.PostProcess.ScreenReflections;
    const ScreenReflectionTraceShape Shape = ScreenReflectionTraceShapeFor(ReflectionConfig.Quality);
    ScreenReflectionPushConstants Shared{};
    Shared.GlobalsBindless = FrameBuffers.Globals.GetBindlessIndex(F.RingSlot);
    Shared.StepCount = Shape.StepCount;
    Shared.NoiseFrame = static_cast<u32>(TemporalFrame() % 64ULL);
    Shared.MaxRoughness = std::clamp(ReflectionConfig.MaxRoughness, 0.0f, 1.0f);
    SetViewShape(Shared, F);
    Shared.OutputInverseResolution =
        1.0f / core::Vec2{core::UVec2{Targets.ScreenReflectionWidth, Targets.ScreenReflectionHeight}};
    Shared.MaxDistanceM = std::max(ReflectionConfig.MaxDistanceM, 0.0f);
    Shared.ThicknessM = std::max(ReflectionConfig.ThicknessM, 0.0f);
    Shared.CameraOriginDelta = core::Vec4{
        static_cast<f32>(F.Camera.WorldOrigin.X - CameraHistory.PreviousCameraOrigin.X),
        static_cast<f32>(F.Camera.WorldOrigin.Y - CameraHistory.PreviousCameraOrigin.Y),
        static_cast<f32>(F.Camera.WorldOrigin.Z - CameraHistory.PreviousCameraOrigin.Z),
        0.0f,
    };
    const RenderAdvancedSettings& Advanced = ActiveScene.PostProcess.Advanced;
    Shared.RefineStepCount = std::min(Advanced.ScreenReflectionRefineSteps, 16u);
    Shared.ScreenEdgeFade = std::max(Advanced.ScreenReflectionEdgeFadeFraction, 0.001f);
    Shared.ThicknessPerM = Advanced.ScreenReflectionThicknessPerM;
    return Shared;
}

// Puts the front panes of glass over the surfaces the reflections are traced from.
void Renderer::ImplState::AddGlassReflectorPasses(const FrameState& F, const ScreenReflectionPushConstants& Shared) {
    if (F.ReflectionDepth == nullptr) {
        return;
    }
    AddFullscreenPass(
        "ReflectionDepthCopyPass",
        Pipelines.ReflectionDepthCopyPipeline,
        F.ViewW,
        F.ViewH,
        [&](RenderGraph::PassBuilder& Builder) {
            ScreenReflectionPushConstants Push = Shared;
            Push.DepthBindless = Builder.ReadTexture(*F.PrepassDepth);
            Builder.WriteClearedDepth(*F.ReflectionDepth);
            return Push;
        }
    );
    Graph.AddPass(
        "GlassNormalRoughnessPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteOverDepth(*F.ReflectionDepth);
            Builder.WriteOverColor(Targets.PrepassNormalRoughness);
            PbrPushConstants Push = ReadPbrGeometry(F, Builder);
            Push.PassFlags = interop::PassFlagNoSceneDepth;
            return Push;
        },
        [this, &F](rhi::CommandList& PassCommand, const PbrPushConstants& Push) {
            PassCommand.SetSceneViewport(F.ViewW, F.ViewH);
            BindMeshBuffers(PassCommand);
            for (const ExplicitDraw& Draw : F.TransparentDraws | std::views::filter(IsTracedGlass)) {
                const rhi::GraphicsPipelineHandle Pipeline = Draw.DoubleSided
                    ? Pipelines.GlassNormalRoughnessDoubleSidedPipeline
                    : Pipelines.GlassNormalRoughnessSingleSidedPipeline;
                DrawExplicitInstance(PassCommand, F, Pipeline, Push, Draw.InstanceIndex);
            }
        }
    );
}

void Renderer::ImplState::AddScreenReflectionPasses(FrameState& F) {
    if (!F.RunScreenReflections) {
        return;
    }
    const u32 OutputW = Targets.ScreenReflectionWidth;
    const u32 OutputH = Targets.ScreenReflectionHeight;

    const u32 PreviousIndex = 1u - static_cast<u32>(RenderedFrames % 2ULL);
    const bool HasAccumulated =
        RenderedFrames > 0u && Targets.ScreenReflectionAccumulatedFrame == std::optional{RenderedFrames - 1u};
    Targets.ScreenReflectionAccumulatedFrame = RenderedFrames;
    LastStats.ScreenReflectionsRendered = true;

    const ScreenReflectionPushConstants Shared = MakeScreenReflectionSettings(F);
    AddGlassReflectorPasses(F, Shared);
    GraphTexture& SurfaceDepth = F.ReflectionDepth != nullptr ? *F.ReflectionDepth : *F.PrepassDepth;
    const rhi::GraphicsPipelineHandle TracePipeline =
        RayScene.Active ? Pipelines.ScreenReflectionTraceWithRaysPipeline : Pipelines.ScreenReflectionTracePipeline;
    AddFullscreenPass(
        "ScreenReflectionTracePass",
        TracePipeline,
        OutputW,
        OutputH,
        [&](RenderGraph::PassBuilder& Builder) {
            ScreenReflectionPushConstants Push = Shared;
            Push.DepthBindless = Builder.ReadTexture(SurfaceDepth);
            Push.NormalRoughnessBindless = Builder.ReadTexture(Targets.PrepassNormalRoughness);
            Push.HistoryBindless = Builder.ReadTexture(Targets.TaaHistory[PreviousIndex]);
            if (RayScene.Active) {
                ReadRayHitGeometry(F, Builder);
            }
            Builder.WriteOverColor(Targets.ScreenReflection[TracedReflectionIndex]);
            Builder.WriteOverColor(Targets.ScreenReflection[ReflectionHitDistanceIndex]);
            return Push;
        }
    );
    AddFullscreenPass(
        "ScreenReflectionResolvePass",
        Pipelines.ScreenReflectionResolvePipeline,
        OutputW,
        OutputH,
        [&](RenderGraph::PassBuilder& Builder) {
            ScreenReflectionPushConstants Push = Shared;
            Push.DepthBindless = Builder.ReadTexture(SurfaceDepth);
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
        }
    );
}

}  // namespace plana::render
