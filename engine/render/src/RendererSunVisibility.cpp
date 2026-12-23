#include "RendererState.h"

namespace plana::render {

bool Renderer::ImplState::WantsSunVisibility(const FrameState& F) const {
    const RenderPostProcessSettings& PostProcess = ActiveScene.PostProcess;
    // One ray per pixel is noise until TAA blends the frames.
    return PostProcess.RayTracedSunShadows && PostProcess.AntiAliasing == AntiAliasingMode::Taa &&
        !F.CpuInstances.empty() && ActiveScene.Environment.SunIntensity > 0.0f &&
        RhiDevice.GetProperties().SupportsRayQuery && Pipelines.SunVisibilityTracePipeline.IsValid() &&
        Pipelines.SunVisibilityFilterPipeline.IsValid();
}

bool Renderer::ImplState::WantsPanelVisibility(const FrameState& F) const {
    const RenderPostProcessSettings& PostProcess = ActiveScene.PostProcess;
    return PostProcess.RayTracedSunShadows && PostProcess.AntiAliasing == AntiAliasingMode::Taa &&
        !F.CpuInstances.empty() && RhiDevice.GetProperties().SupportsRayQuery &&
        std::ranges::any_of(ActiveScene.LocalLights, [](const RenderLocalLight& Light) {
               return Light.Type == RenderLocalLightType::Rect && Light.CastShadows;
           });
}

SunVisibilityPushConstants Renderer::ImplState::MakeVisibilitySettings(const FrameState& F) const {
    SunVisibilityPushConstants Shared{};
    Shared.GlobalsBindless = FrameBuffers.GlobalsBindless[F.RingSlot];
    Shared.NoiseFrame = static_cast<u32>(TemporalFrame() % 64ULL);
    Shared.DepthInverseResolution =
        core::Vec2{1.0f / static_cast<f32>(std::max(1u, F.ViewW)), 1.0f / static_cast<f32>(std::max(1u, F.ViewH))};
    Shared.JitterNdc = F.ScreenJitterNdc;
    Shared.NearPlane = F.Camera.NearPlane;
    Shared.FarPlane = F.Camera.FarPlane;
    const ViewShape View = F.Camera.ComputeViewShape();
    Shared.HalfSlopeX = View.HalfSlope.x;
    Shared.HalfSlopeY = View.HalfSlope.y;
    Shared.HalfOffsetX = View.HalfOffset.x;
    Shared.HalfOffsetY = View.HalfOffset.y;
    Shared.Orthographic = F.Camera.Orthographic ? 1u : 0u;
    return Shared;
}

void Renderer::ImplState::AddSunVisibilityPasses(const FrameState& F) {
    if (!F.RunSunVisibility) {
        return;
    }
    const SunVisibilityPushConstants Shared = MakeVisibilitySettings(F);
    const auto DrawWith = [this, W = F.ViewW, H = F.ViewH](rhi::GraphicsPipelineHandle Pipeline) {
        return [this, W, H, Pipeline](rhi::CommandList& PassCommand, const SunVisibilityPushConstants& Push) {
            PassCommand.SetFullscreenViewport(W, H);
            PassCommand.BindGraphicsPipeline(Pipeline);
            PassCommand.PushConstants(Pipeline, &Push, sizeof(Push), 0);
            PassCommand.Draw(3, 1, 0, 0);
            ++LastStats.DrawCalls;
        };
    };
    Graph.AddPass(
        "SunVisibilityTracePass",
        [&](RenderGraph::PassBuilder& Builder) {
            SunVisibilityPushConstants Push = Shared;
            Push.DepthBindless = Builder.ReadTexture(*F.PrepassDepth);
            ReadRayHitGeometry(F, Builder);
            Builder.WriteOverColor(Targets.TracedSunVisibility);
            return Push;
        },
        DrawWith(Pipelines.SunVisibilityTracePipeline)
    );
    Graph.AddPass(
        "SunVisibilityFilterPass",
        [&](RenderGraph::PassBuilder& Builder) {
            SunVisibilityPushConstants Push = Shared;
            Push.DepthBindless = Builder.ReadTexture(*F.PrepassDepth);
            Push.SourceBindless = Builder.ReadTexture(Targets.TracedSunVisibility);
            Builder.WriteOverColor(Targets.SunVisibility);
            return Push;
        },
        DrawWith(Pipelines.SunVisibilityFilterPipeline)
    );
}

void Renderer::ImplState::AddPanelVisibilityPasses(const FrameState& F) {
    if (!F.RunPanelVisibility) {
        return;
    }
    const SunVisibilityPushConstants Shared = MakeVisibilitySettings(F);
    const auto DrawWith = [this, W = F.ViewW, H = F.ViewH](rhi::GraphicsPipelineHandle Pipeline) {
        return [this, W, H, Pipeline](rhi::CommandList& PassCommand, const SunVisibilityPushConstants& Push) {
            PassCommand.SetFullscreenViewport(W, H);
            PassCommand.BindGraphicsPipeline(Pipeline);
            PassCommand.PushConstants(Pipeline, &Push, sizeof(Push), 0);
            PassCommand.Draw(3, 1, 0, 0);
            ++LastStats.DrawCalls;
        };
    };
    Graph.AddPass(
        "PanelVisibilityTracePass",
        [&](RenderGraph::PassBuilder& Builder) {
            SunVisibilityPushConstants Push = Shared;
            Push.DepthBindless = Builder.ReadTexture(*F.PrepassDepth);
            Push.NormalRoughnessBindless = Builder.ReadTexture(Targets.PrepassNormalRoughness);
            ReadRayHitGeometry(F, Builder);
            Builder.WriteOverColor(Targets.TracedPanelVisibility[0]);
            Builder.WriteOverColor(Targets.TracedPanelVisibility[1]);
            return Push;
        },
        DrawWith(Pipelines.PanelVisibilityTracePipeline)
    );
    Graph.AddPass(
        "PanelVisibilityFilterPass",
        [&](RenderGraph::PassBuilder& Builder) {
            SunVisibilityPushConstants Push = Shared;
            Push.DepthBindless = Builder.ReadTexture(*F.PrepassDepth);
            Push.SourceBindless = Builder.ReadTexture(Targets.TracedPanelVisibility[0]);
            Push.SpecularBindless = Builder.ReadTexture(Targets.TracedPanelVisibility[1]);
            Builder.WriteOverColor(Targets.PanelVisibility[0]);
            Builder.WriteOverColor(Targets.PanelVisibility[1]);
            return Push;
        },
        DrawWith(Pipelines.PanelVisibilityFilterPipeline)
    );
}

}  // namespace plana::render
