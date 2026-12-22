#include "RendererState.h"

namespace plana::render {

void Renderer::ImplState::ResizeSwapchainTargetsIfNeeded() {
    if (!RhiDevice.HasSwapchain()) {
        return;
    }
    const u32 SwapW = RhiDevice.GetSwapchainWidth();
    const u32 SwapH = RhiDevice.GetSwapchainHeight();
    if (SwapW > 0 && SwapH > 0 && (SwapW != TargetWidth || SwapH != TargetHeight)) {
        (void)RecreateRenderTargets(SwapW, SwapH);
    }
}

void Renderer::ImplState::ResizeViewportTargetsIfNeeded() {
    if (ViewportCompositionMode) {
        const u32 DesiredW = (RequestedViewportWidth > 0) ? RequestedViewportWidth : TargetWidth;
        const u32 DesiredH = (RequestedViewportHeight > 0) ? RequestedViewportHeight : TargetHeight;
        if (DesiredW != ViewportWidth || DesiredH != ViewportHeight) {
            (void)RecreateViewportTargets(DesiredW, DesiredH);
        }
    } else if (ViewportWidth != TargetWidth || ViewportHeight != TargetHeight) {
        (void)RecreateViewportTargets(TargetWidth, TargetHeight);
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

    F.RenderGraphSceneColor = Graph.ImportTexture("SceneColor", Targets.SceneColor, Targets.SceneColorState);
    F.RenderGraphSceneDepth = Graph.ImportTexture("SceneDepth", Targets.SceneDepth, Targets.SceneDepthState);
    F.RenderGraphReadback =
        Graph.ImportBuffer("ReadbackStaging", Targets.ReadbackBuffer, rhi::ResourceState::Undefined);
    F.RenderGraphViewportColor = ViewportCompositionMode
        ? Graph.ImportTexture("ViewportColor", Targets.ViewportColor, Targets.ViewportColorState)
        : F.RenderGraphSceneColor;
    F.RenderGraphViewportDepth = ViewportCompositionMode
        ? Graph.ImportTexture("ViewportDepth", Targets.ViewportDepth, Targets.ViewportDepthState)
        : F.RenderGraphSceneDepth;
    F.HasSelectionOutline = !F.SelectedDraws.empty();

    ImportPbrResources(F);
}

void Renderer::ImplState::AddFramePasses(FrameState& F) {
    AddParticleStepPasses(F);
    AddCullPasses(F);
    AddShadowPasses(F);
    AddReflectionProbeCapturePasses(F);
    AddRayScenePass();
    AddProbeGiPasses(F);
    AddPrepassAndOcclusionPasses(F);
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
        Graph.AddPass(
            "OffscreenReadbackPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.ReadTexture(F.RenderGraphSceneColor, rhi::ResourceState::TransferSource);
                Builder.WriteBuffer(F.RenderGraphReadback, rhi::ResourceState::TransferDestination);
                Builder.MarkSideEffect();
            },
            [this](rhi::CommandList& PassCommand) {
                PassCommand.CopyTextureToBuffer(Targets.SceneColor, Targets.ReadbackBuffer);
            }
        );
    }
    if (RhiDevice.HasSwapchain()) {
        Graph.AddPass(
            "SwapchainPresentBlitPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.ReadTexture(F.RenderGraphSceneColor, rhi::ResourceState::TransferSource);
                Builder.MarkSideEffect();
            },
            [this](rhi::CommandList& PassCommand) {
                PassCommand.BlitToSwapchain(Targets.SceneColor);
            }
        );
    }
}

void Renderer::ImplState::StoreFinalResourceStates(const FrameState& F) {
    const auto StoreIfUsed = [this](RenderGraphTextureHandle Handle, rhi::ResourceState& State) {
        if (Handle.IsValid()) {
            State = Graph.GetFinalTextureState(Handle);
        }
    };
    Targets.SceneColorState = Graph.GetFinalTextureState(F.RenderGraphSceneColor);
    Targets.SceneDepthState = Graph.GetFinalTextureState(F.RenderGraphSceneDepth);
    if (ViewportCompositionMode) {
        Targets.ViewportColorState = Graph.GetFinalTextureState(F.RenderGraphViewportColor);
        Targets.ViewportDepthState = Graph.GetFinalTextureState(F.RenderGraphViewportDepth);
    }
    StoreIfUsed(F.RenderGraphHdrColor, Targets.HdrColorState);
    StoreIfUsed(F.RenderGraphVelocity, Targets.VelocityState);
    StoreIfUsed(F.RenderGraphShadowArray, Shadows.ShadowArrayState);
    StoreIfUsed(F.RenderGraphLocalShadowAtlas, Shadows.LocalShadowAtlasState);
    for (u32 Index = 0; Index < MaxShadowCascades; ++Index) {
        StoreIfUsed(F.RenderGraphCascadeCasterMaps[Index], Shadows.CascadeCasterMaps[Index].State);
    }
    StoreIfUsed(F.RenderGraphLocalCasterMap, Shadows.LocalCasterMap.State);
    StoreIfUsed(F.RenderGraphGiIrradianceAtlas, ProbeGi.IrradianceAtlas.State);
    StoreIfUsed(F.RenderGraphGiDistanceAtlas, ProbeGi.DistanceAtlas.State);
    if (F.RenderGraphLdrTemporary != F.RenderGraphViewportColor) {
        StoreIfUsed(F.RenderGraphLdrTemporary, Targets.LdrTemporaryState);
    }
    StoreIfUsed(F.RenderGraphSelectionMask, Targets.SelectionMaskState);
    StoreIfUsed(F.RenderGraphParticleReactive, Targets.ParticleReactiveState);
    StoreIfUsed(F.RenderGraphParticleRefractionShift, Targets.ParticleRefractionShiftState);
    StoreIfUsed(F.RenderGraphRefractedHdr, Targets.RefractedHdrColorState);
    StoreIfUsed(F.RenderGraphPrepassDepth, Targets.PrepassDepthState);
    StoreIfUsed(F.RenderGraphToonHairDepth, Targets.ToonHairDepthState);
    for (u32 Index = 0; Index < 2u; ++Index) {
        StoreIfUsed(F.RenderGraphScreenOcclusion[Index], Targets.ScreenOcclusionStates[Index]);
    }
    for (u32 Index = 0; Index < ScreenReflectionTargetCount; ++Index) {
        StoreIfUsed(F.RenderGraphScreenReflection[Index], Targets.ScreenReflectionStates[Index]);
    }
    StoreIfUsed(F.RenderGraphPrepassNormalRoughness, Targets.PrepassNormalRoughnessState);
    StoreIfUsed(F.RenderGraphDofColor, Targets.DofColorState);
    StoreIfUsed(F.RenderGraphMotionBlurColor, Targets.MotionBlurColorState);
    StoreBloomChainStates(Targets.BloomChain, F.BloomFrame);
    StoreBloomChainStates(Targets.DiffusionChain, F.DiffusionFrame);
    StoreReflectionProbeStates(F);
}

}  // namespace plana::render
