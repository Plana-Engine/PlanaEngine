#include "RendererState.h"

namespace plana::render {

void Renderer::ImplState::AddRectLightVisibilityPasses(const FrameState& F) {
    if (!F.RunRectLightVisibility) {
        return;
    }
    RectLightVisibilityPushConstants Shared{};
    Shared.GlobalsBindless = FrameBuffers.Globals.GetBindlessIndex(F.RingSlot);
    Shared.NoiseFrame = static_cast<u32>(TemporalFrame() % 64ULL);
    SetViewShape(Shared, F);

    AddFullscreenPass(
        "RectLightVisibilityTracePass",
        Pipelines.RectLightVisibilityTracePipeline,
        F.ViewW,
        F.ViewH,
        [&](RenderGraph::PassBuilder& Builder) {
            RectLightVisibilityPushConstants Push = Shared;
            Push.DepthBindless = Builder.ReadTexture(Targets.PrepassDepth);
            Push.NormalRoughnessBindless = Builder.ReadTexture(Targets.PrepassNormalRoughness);
            ReadRayHitGeometry(F, Builder);
            for (GraphTexture& Traced : Targets.TracedRectLightBlocked) {
                Builder.WriteOverColor(Traced);
            }
            return Push;
        }
    );
    AddFullscreenPass(
        "RectLightVisibilityFilterPass",
        Pipelines.RectLightVisibilityFilterPipeline,
        F.ViewW,
        F.ViewH,
        [&](RenderGraph::PassBuilder& Builder) {
            RectLightVisibilityPushConstants Push = Shared;
            Push.DepthBindless = Builder.ReadTexture(Targets.PrepassDepth);
            Push.DiffuseBindless = Builder.ReadTexture(Targets.TracedRectLightBlocked[0]);
            Push.SpecularBindless = Builder.ReadTexture(Targets.TracedRectLightBlocked[1]);
            for (GraphTexture& Filtered : Targets.RectLightVisibility) {
                Builder.WriteOverColor(Filtered);
            }
            return Push;
        }
    );
}

}  // namespace plana::render
