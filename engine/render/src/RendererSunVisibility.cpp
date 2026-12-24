#include "RendererState.h"

namespace plana::render {

bool Renderer::ImplState::WantsTracedShadows() const {
    const RenderPostProcessSettings& PostProcess = ActiveScene.PostProcess;
    // One ray per pixel is noise until TAA blends the frames.
    return PostProcess.RayTracedShadows && PostProcess.AntiAliasing == AntiAliasingMode::Taa &&
        RhiDevice.GetProperties().SupportsRayQuery;
}

void Renderer::ImplState::AddSunVisibilityPasses(const FrameState& F) {
    if (!F.RunSunVisibility) {
        return;
    }
    SunVisibilityPushConstants Shared{};
    Shared.GlobalsBindless = FrameBuffers.Globals.GetBindlessIndex(F.RingSlot);
    Shared.NoiseFrame = static_cast<u32>(TemporalFrame() % 64ULL);
    SetViewShape(Shared, F);

    AddFullscreenPass(
        "SunVisibilityTracePass",
        Pipelines.SunVisibilityTracePipeline,
        F.ViewW,
        F.ViewH,
        [&](RenderGraph::PassBuilder& Builder) {
            SunVisibilityPushConstants Push = Shared;
            Push.DepthBindless = Builder.ReadTexture(Targets.PrepassDepth);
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
            Push.DepthBindless = Builder.ReadTexture(Targets.PrepassDepth);
            Push.SourceBindless = Builder.ReadTexture(Targets.TracedSunVisibility);
            Builder.WriteOverColor(Targets.SunVisibility);
            return Push;
        }
    );
}

}  // namespace plana::render
