#include "RendererState.h"

namespace plana::render {

void Renderer::ImplState::ResizeSwapchainTargetsIfNeeded() {
    if (!RhiDevice.HasSwapchain()) {
        return;
    }
    const u32 SwapW = RhiDevice.GetSwapchainWidth();
    const u32 SwapH = RhiDevice.GetSwapchainHeight();
    if (SwapW > 0 && SwapH > 0 && (SwapW != TargetWidth || SwapH != TargetHeight)) {
        if (!RecreateRenderTargets(SwapW, SwapH)) {
            PLANA_LOG_ERROR("Render targets of {}x{} could not be created", SwapW, SwapH);
        }
    }
}

void Renderer::ImplState::ResizeViewportTargetsIfNeeded() {
    const u32 DesiredW = (ViewportCompositionMode && RequestedViewportWidth > 0) ? RequestedViewportWidth : TargetWidth;
    const u32 DesiredH =
        (ViewportCompositionMode && RequestedViewportHeight > 0) ? RequestedViewportHeight : TargetHeight;
    if ((DesiredW != ViewportWidth || DesiredH != ViewportHeight) && !RecreateViewportTargets(DesiredW, DesiredH)) {
        PLANA_LOG_ERROR("Viewport targets of {}x{} could not be created", DesiredW, DesiredH);
    }
}

void Renderer::ImplState::SetUpFrameView(FrameState& F) {
    F.RingSlot = RhiDevice.GetCurrentFrameSlot() % FrameRingSlots;
    F.ViewW = ViewportCompositionMode ? ViewportWidth : TargetWidth;
    F.ViewH = ViewportCompositionMode ? ViewportHeight : TargetHeight;
    F.Camera = ActiveScene.Camera;
    if (F.ViewH > 0) {
        F.Camera.AspectRatio = static_cast<f32>(F.ViewW) / static_cast<f32>(F.ViewH);
    }
    F.UnjitteredViewProj = F.Camera.ComputeCameraRelativeViewProj();
}

void Renderer::ImplState::BeginFrameGraph(FrameState& F) {
    LastStats = RenderFrameStats{};
    LastStats.LocalLights = LightClusters.LastClusterStats.LightCount;
    LastStats.LightClustersNonEmpty = LightClusters.LastClusterStats.NonEmptyClusters;
    LastStats.MaxLightsPerCluster = LightClusters.LastClusterStats.MaxLightsPerCluster;
    LastStats.AverageLightsPerCluster = LightClusters.LastClusterStats.AverageLightsPerNonEmptyCluster;
    Graph.Reset();

    F.ViewportColor = ViewportCompositionMode ? &Targets.ViewportColor : &Targets.SceneColor;
    F.ViewportDepth = ViewportCompositionMode ? &Targets.ViewportDepth : &Targets.SceneDepth;
    F.ResolvedHdr = &Targets.HdrSceneColor;
    F.HasSelectionOutline = !F.SelectedDraws.empty();

    LastStats.InstancesSubmitted = F.PbrInstanceCount;
    LastStats.TrianglesSubmitted = F.TotalPbrTriangles;
    LastStats.ShadowCascadesRendered = F.ActiveCascadeCount;
    LastStats.UploadedAssetBytes = AssetCache.GetLastFrameUploadedBytes();
    LastStats.ToonInstances = F.ToonInstanceCount;
    LastStats.HairStencilInstances = F.HairStencilInstanceCount;
}

void Renderer::ImplState::AddFramePasses(FrameState& F) {
    AddDeformPass(F);
    AddParticleStepPasses(F);
    AddCullPasses(F);
    AddShadowPasses(F);
    AddReflectionProbeCapturePasses(F);
    AddRayScenePass();
    AddProbeGiPasses(F);
    AddPrepassAndOcclusionPasses(F);
    AddSunVisibilityPasses(F);
    AddCustomNormalRoughnessPass(F);
    AddPanelVisibilityPasses(F);
    AddGiLookupPass(F);
    AddScreenReflectionPasses(F);
    AddOpaquePass(F);
    AddOutlineAndSeeThroughPasses(F);
    AddVolumetricFogPasses(F);
    AddTransparentAndParticlePasses(F);
    AddTaaAndDofPasses(F);
    AddMotionBlurPass(F);
    AddExposureAndBloomPasses(F);
    AddToneMapPasses(F);

    if (F.HasSelectionOutline) {
        AddSelectionOutlinePass(F);
    }
    if (F.HasDebugLines) {
        AddDebugLinePass(F);
    }
    if (ViewportCompositionMode || F.HasOverlay) {
        AddOverlayCompositionPass(F);
    }
    if (F.DoCapture) {
        GraphTexture* const Captured = F.CaptureViewport ? &Targets.ViewportColor : &Targets.SceneColor;
        Graph.AddPass(
            "OffscreenReadbackPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.ReadTexture(*Captured, rhi::ResourceState::TransferSource);
                Builder.WriteBuffer(Targets.ReadbackBuffer, rhi::ResourceState::TransferDestination);
                Builder.MarkSideEffect();
            },
            [this, Captured](rhi::CommandList& PassCommand) {
                PassCommand.CopyTextureToBuffer(Captured->GetHandle(), Targets.ReadbackBuffer.GetHandle());
            }
        );
    }
    if (RhiDevice.HasSwapchain()) {
        Graph.AddPass(
            "SwapchainPresentBlitPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.ReadTexture(Targets.SceneColor, rhi::ResourceState::TransferSource);
                Builder.MarkSideEffect();
            },
            [this](rhi::CommandList& PassCommand) {
                PassCommand.BlitToSwapchain(Targets.SceneColor.GetHandle());
            }
        );
    }
}

}  // namespace plana::render
