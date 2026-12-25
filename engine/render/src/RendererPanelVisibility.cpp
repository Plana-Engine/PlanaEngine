#include "RendererState.h"

namespace plana::render {

void Renderer::ImplState::AddPanelVisibilityPasses(const FrameState& F) {
    if (!F.RunPanelVisibility) {
        return;
    }
    PanelVisibilityPushConstants Shared{};
    Shared.GlobalsBindless = FrameBuffers.Globals.GetBindlessIndex(F.RingSlot);
    Shared.NoiseFrame = static_cast<u32>(TemporalFrame() % 64ULL);
    SetViewShape(Shared, F);

    AddFullscreenPass(
        "PanelVisibilityTracePass",
        Pipelines.PanelVisibilityTracePipeline,
        F.ViewW,
        F.ViewH,
        [&](RenderGraph::PassBuilder& Builder) {
            PanelVisibilityPushConstants Push = Shared;
            Push.DepthBindless = Builder.ReadTexture(Targets.PrepassDepth);
            Push.NormalRoughnessBindless = Builder.ReadTexture(Targets.PrepassNormalRoughness);
            ReadRayHitGeometry(F, Builder);
            for (GraphTexture& Traced : Targets.TracedPanelVisibility) {
                Builder.WriteOverColor(Traced);
            }
            return Push;
        }
    );
    AddFullscreenPass(
        "PanelVisibilityFilterPass",
        Pipelines.PanelVisibilityFilterPipeline,
        F.ViewW,
        F.ViewH,
        [&](RenderGraph::PassBuilder& Builder) {
            PanelVisibilityPushConstants Push = Shared;
            Push.DepthBindless = Builder.ReadTexture(Targets.PrepassDepth);
            Push.DiffuseBindless = Builder.ReadTexture(Targets.TracedPanelVisibility[0]);
            Push.SpecularBindless = Builder.ReadTexture(Targets.TracedPanelVisibility[1]);
            for (GraphTexture& Filtered : Targets.PanelVisibility) {
                Builder.WriteOverColor(Filtered);
            }
            return Push;
        }
    );
}

}  // namespace plana::render
