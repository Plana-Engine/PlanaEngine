#include "RendererState.h"

namespace plana::render {

bool Renderer::ImplState::WantsSunVisibility() const {
    const RenderPostProcessSettings& PostProcess = ActiveScene.PostProcess;
    // One ray per pixel is noise until TAA blends the frames.
    return PostProcess.RayTracedShadows && PostProcess.AntiAliasing == AntiAliasingMode::Taa &&
        ActiveScene.Environment.SunIntensity > 0.0f && RhiDevice.GetProperties().SupportsRayQuery;
}

void Renderer::ImplState::AddSunVisibilityPasses(const FrameState& F) {
    if (!F.RunSunVisibility) {
        return;
    }
    const ViewShape View = F.Camera.ComputeViewShape();
    SunVisibilityPushConstants Shared{};
    Shared.GlobalsBindless = FrameBuffers.Globals.GetBindlessIndex(F.RingSlot);
    Shared.NoiseFrame = static_cast<u32>(TemporalFrame() % 64ULL);
    Shared.DepthInverseResolution = F.InverseViewSize;
    Shared.JitterNdc = F.ScreenJitterNdc;
    Shared.NearPlane = F.Camera.NearPlane;
    Shared.FarPlane = F.Camera.FarPlane;
    Shared.HalfSlopeX = View.HalfSlope.x;
    Shared.HalfSlopeY = View.HalfSlope.y;
    Shared.HalfOffsetX = View.HalfOffset.x;
    Shared.HalfOffsetY = View.HalfOffset.y;
    Shared.Orthographic = F.Camera.Orthographic ? 1u : 0u;

    AddFullscreenPass(
        "SunVisibilityTracePass",
        Pipelines.SunVisibilityTracePipeline,
        F.ViewW,
        F.ViewH,
        [&](RenderGraph::PassBuilder& Builder) {
            SunVisibilityPushConstants Push = Shared;
            Push.DepthBindless = Builder.ReadTexture(*F.PrepassDepth);
            ReadRayHitGeometry(F, Builder);
            Builder.WriteOverColor(Targets.TracedSunVisibility);
            return Push;
        }
    );
    AddFullscreenPass(
        "SunVisibilityFilterPass",
        Pipelines.SunVisibilityFilterPipeline,
        F.ViewW,
        F.ViewH,
        [&](RenderGraph::PassBuilder& Builder) {
            SunVisibilityPushConstants Push = Shared;
            Push.DepthBindless = Builder.ReadTexture(*F.PrepassDepth);
            Push.SourceBindless = Builder.ReadTexture(Targets.TracedSunVisibility);
            Builder.WriteOverColor(Targets.SunVisibility);
            return Push;
        }
    );
}

}  // namespace plana::render
