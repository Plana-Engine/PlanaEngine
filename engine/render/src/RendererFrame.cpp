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
    F.ViewW = ViewportCompositionMode ? ViewportWidth : TargetWidth;
    F.ViewH = ViewportCompositionMode ? ViewportHeight : TargetHeight;
    F.ViewSize = core::Vec2{static_cast<f32>(F.ViewW), static_cast<f32>(F.ViewH)};
    F.InverseViewSize = 1.0f / F.ViewSize;
    F.Camera = ActiveScene.Camera;
    F.Camera.AspectRatio = F.ViewSize.x / F.ViewSize.y;
    F.UnjitteredViewProj = F.Camera.ComputeCameraRelativeViewProj();
    F.CameraPlanes = ExtractFrustumPlanesZo(F.UnjitteredViewProj);
    F.PreviousCameraOrigin =
        CameraHistory.HasPreviousCamera ? CameraHistory.PreviousCameraOrigin : F.Camera.WorldOrigin;

    F.PostSettings = ActiveScene.PostProcess;
    F.RawVisualizationMode = IsRawVisualizationMode(F.PostSettings.VisualizationMode);
    if (F.RawVisualizationMode) {
        F.PostSettings.DepthOfField.Enabled = false;
        F.PostSettings.MotionBlur.Enabled = false;
        F.PostSettings.Bloom.Enabled = false;
        F.PostSettings.ColorGrading.Enabled = false;
        F.PostSettings.ToneMapper = ToneMapOperator::Neutral;
    }
}

void Renderer::ImplState::BeginFrameGraph(FrameState& F) {
    LastStats = RenderFrameStats{};
    LastStats.LocalLights = LightClusters.LastClusterStats.LightCount;
    LastStats.LightClustersNonEmpty = LightClusters.LastClusterStats.NonEmptyClusters;
    LastStats.MaxLightsPerCluster = LightClusters.LastClusterStats.MaxLightsPerCluster;
    LastStats.AverageLightsPerCluster = LightClusters.LastClusterStats.AverageLightsPerNonEmptyCluster;
    Graph.Reset();

    F.ViewportColor = ViewportCompositionMode ? &Targets.ViewportColor : &Targets.WindowColor;
    F.ViewportDepth = ViewportCompositionMode ? &Targets.ViewportDepth : &Targets.WindowDepth;
    F.ResolvedHdr = &Targets.HdrSceneColor;

    LastStats.InstancesSubmitted = F.PbrInstanceCount;
    LastStats.TrianglesSubmitted = F.TotalPbrTriangles;
    LastStats.MeshCopies = F.MeshCopiesDrawn;
    LastStats.ShadowCascadesRendered = F.ActiveCascadeCount;
    LastStats.UploadedAssetBytes = AssetCache.GetLastFrameUploadedBytes();
    LastStats.ToonInstances = F.ToonInstanceCount;
    LastStats.HairStencilInstances = F.HairStencilInstanceCount;
}

void Renderer::ImplState::AddFramePasses(FrameState& F) {
    AddDeformPass(F);
    AddSeaMeshPass(F);
    AddParticleStepPasses(F);
    AddWaterRipplePasses(F);
    AddCullPasses(F);
    AddShadowPasses(F);
    AddSkyCoverPass(F);
    AddRayScenePass();
    AddProbeGiPasses(F);
    AddReflectionProbeCapturePasses(F);
    if (!DrawsOnlyLight) {
        AddImagePasses(F);
    }
    AddOutputPasses(F);

    CameraHistory.PreviousCameraOrigin = F.Camera.WorldOrigin;
    CameraHistory.PreviousUnjitteredViewProj = F.UnjitteredViewProj;
    CameraHistory.HasPreviousCamera = true;
}

void Renderer::ImplState::AddImagePasses(FrameState& F) {
    AddPrepassAndOcclusionPasses(F);
    AddSunVisibilityPasses(F);
    AddRectLightVisibilityPasses(F);
    AddGiLookupPass(F);
    AddScreenReflectionPasses(F);
    AddOpaquePass(F);
    AddCharacterOutlinePass(F);
    AddToonSeeThroughPass(F);
    AddVolumetricFogPasses(F);
    AddFogAndAirPass(F);
    AddTransparentAndParticlePasses(F);
    AddPrecipitationPasses(F);
    AddTaaPass(F);
    AddDepthOfFieldPass(F);
    AddMotionBlurPass(F);
    AddExposurePasses(F);
    AddLocalExposurePasses(F);
    AddBloomPasses(F);
    AddToneMapPasses(F);

    if (!F.SelectedDraws.empty()) {
        AddSelectionOutlinePass(F);
    }
    if (F.LineVertices > 0u) {
        AddDebugLinePass(F);
    }
    AddUiPasses(F);
}

void Renderer::ImplState::AddOutputPasses(const FrameState& F) {
    if (F.DoCapture) {
        GraphTexture* const Captured = F.CaptureViewport ? &Targets.ViewportColor : &Targets.WindowColor;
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
                Builder.ReadTexture(Targets.WindowColor, rhi::ResourceState::TransferSource);
                Builder.MarkSideEffect();
            },
            [this](rhi::CommandList& PassCommand) {
                PassCommand.BlitToSwapchain(Targets.WindowColor.GetHandle());
            }
        );
    }
    if (!F.DoCapture && !RhiDevice.HasSwapchain()) {
        // Nothing reads the image, so without this the graph would drop every pass that draws it.
        Graph.AddPass(
            "KeepSceneColorPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.ReadTexture(Targets.WindowColor);
                Builder.MarkSideEffect();
            },
            [](rhi::CommandList&) {}
        );
    }
}

}  // namespace plana::render
