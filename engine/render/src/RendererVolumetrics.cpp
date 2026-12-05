#include "RendererState.h"

namespace plana::render {

bool Renderer::ImplState::EnsureFogVolume(usize Cells) {
    if (Cells <= FogVolumeCells && FogIntegrated.IsValid()) {
        return true;
    }
    PLANA_PROFILE_SCOPE("Renderer::EnsureFogVolume");
    if (FogIntegrated.IsValid()) {
        RhiDevice.WaitIdle();
    }
    const auto ReleaseBuffer = [this](rhi::BufferHandle& Buffer, u32& Bindless) {
        if (Bindless != rhi::Device::InvalidBindlessIndex) {
            RhiDevice.UnregisterBindlessStorageBuffer(Bindless);
            Bindless = rhi::Device::InvalidBindlessIndex;
        }
        if (Buffer.IsValid()) {
            RhiDevice.DestroyBuffer(Buffer);
            Buffer = {};
        }
    };
    const auto CreateBuffer = [this, Cells](rhi::BufferHandle& Buffer, u32& Bindless, const char* Name) {
        Buffer = RhiDevice.CreateBuffer(
            rhi::BufferDescription{
                .SizeBytes = Cells * sizeof(core::Vec4),
                .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::ShaderDeviceAddress,
                .Memory = rhi::MemoryUsage::GpuOnly,
                .DebugName = Name,
            }
        );
        if (!Buffer.IsValid()) {
            return false;
        }
        Bindless = RhiDevice.RegisterBindlessStorageBuffer(Buffer);
        return Bindless != rhi::Device::InvalidBindlessIndex;
    };
    for (u32 Index = 0; Index < 2u; ++Index) {
        ReleaseBuffer(FogScatter[Index], FogScatterBindless[Index]);
    }
    ReleaseBuffer(FogIntegrated, FogIntegratedBindless);
    ReleaseBuffer(FogRaw, FogRawBindless);
    FogVolumeCells = 0;
    FogHistoryValid = false;
    if (!CreateBuffer(FogScatter[0], FogScatterBindless[0], "FogScatter0") ||
        !CreateBuffer(FogScatter[1], FogScatterBindless[1], "FogScatter1") ||
        !CreateBuffer(FogIntegrated, FogIntegratedBindless, "FogIntegrated") ||
        !CreateBuffer(FogRaw, FogRawBindless, "FogRaw")) {
        return false;
    }
    FogScatterStates = {rhi::ResourceState::Undefined, rhi::ResourceState::Undefined};
    FogIntegratedState = rhi::ResourceState::Undefined;
    FogRawState = rhi::ResourceState::Undefined;
    FogVolumeCells = Cells;
    return true;
}

f32 Renderer::ImplState::FogLightChange(const RenderVolumetricSettings& Fog) {
    const auto Luma = [](const core::Vec3& Color) {
        return (0.2126f * Color.x) + (0.7152f * Color.y) + (0.0722f * Color.z);
    };
    std::vector<f32> Signature;
    Signature.reserve(ActiveScene.LocalLights.size() + 1u);
    Signature.push_back(
        std::max(Luma(ActiveScene.Environment.SunColor) * ActiveScene.Environment.SunIntensity, 0.0f) *
        Fog.SunScatterScale
    );
    for (const RenderLocalLight& Light : ActiveScene.LocalLights) {
        Signature.push_back(
            std::max(Luma(Light.Color) * Light.Intensity * Light.VolumetricScale, 0.0f) * Fog.LocalLightScatterScale
        );
    }
    f32 Change = 1.0f;
    if (Signature.size() == FogLightSignature.size()) {
        f32 Diff = 0.0f;
        f32 Total = 0.0f;
        for (usize Index = 0; Index < Signature.size(); ++Index) {
            Diff += std::abs(Signature[Index] - FogLightSignature[Index]);
            Total += std::max(Signature[Index], FogLightSignature[Index]);
        }
        Change = (Total > 1e-6f) ? (Diff / Total) : 0.0f;
    }
    FogLightSignature = std::move(Signature);
    return Change;
}

bool Renderer::ImplState::PrepareVolumetrics(const CameraData& Camera, u32 RingSlot, u32 ViewW, u32 ViewH) {
    FogActive = false;
    const RenderVolumetricSettings& Fog = ActiveScene.Volumetrics;
    if (!Fog.Enabled || IsRawVisualizationMode(ActiveScene.PostProcess.VisualizationMode)) {
        FogHistoryValid = false;
        return true;
    }
    const u32 Tile = std::clamp(Fog.FroxelTileSizePixels, 4u, 32u);
    const u32 GridX = (std::max(ViewW, 1u) + Tile - 1u) / Tile;
    const u32 GridY = (std::max(ViewH, 1u) + Tile - 1u) / Tile;
    const u32 GridZ = std::clamp(Fog.FroxelSlices, 8u, 256u);
    if (!EnsureFogVolume(static_cast<usize>(GridX) * GridY * GridZ)) {
        return false;
    }
    const f32 Near = std::max(Camera.NearPlane, 0.05f);
    const f32 Far = std::max(std::min(Fog.MaxDistanceM, Camera.FarPlane), Near * 2.0f);
    const f32 LogRatio = std::log(Far / Near);
    const core::Vec4 DepthParams{Near, Far, LogRatio, 1.0f / LogRatio};
    const bool SameLayout =
        FogHistoryGrid == std::array<u32, 3>{GridX, GridY, GridZ} && FogHistoryDepthParams == DepthParams;
    bool HistoryValid = FogHistoryValid && SameLayout && HasPreviousCamera && Fog.TemporalBlend > 0.0f;
    // StableFroxels: a light switched, flashed or dimmed this frame (a stage cue) drops the history outright.
    // The neighborhood clamp alone leaves a tail where the beam's spatial gradient widens the clamp box.
    const f32 LightChange = FogLightChange(Fog);
    if (Fog.StableFroxels && LightChange > FogLightResetThreshold) {
        HistoryValid = false;
    }

    const glm::dvec3 OriginDelta(
        Camera.WorldOrigin.X - PreviousCameraOrigin.X,
        Camera.WorldOrigin.Y - PreviousCameraOrigin.Y,
        Camera.WorldOrigin.Z - PreviousCameraOrigin.Z
    );
    const u32 JitterIndex = static_cast<u32>((TemporalFrame() % 16ULL) + 1ULL);
    CpuFogParams.ViewToCameraRelative = glm::inverse(Camera.ComputeCameraRelativeView());
    CpuFogParams.PreviousViewProjFromCurrent =
        PreviousUnjitteredViewProj * glm::translate(core::Mat4{1.0f}, core::Vec3(OriginDelta));
    CpuFogParams.GridX = GridX;
    CpuFogParams.GridY = GridY;
    CpuFogParams.GridZ = GridZ;
    CpuFogParams.TilePixels = Tile;
    CpuFogParams.DepthParams = DepthParams;
    CpuFogParams.AlbedoAndDensity = core::Vec4{Fog.Albedo, Fog.Density};
    CpuFogParams.HeightFog = core::Vec4{
        Fog.HeightDensity,
        static_cast<f32>(Fog.HeightBaseY - Camera.WorldOrigin.Y),
        Fog.HeightFalloff,
        std::clamp(Fog.Anisotropy, -0.95f, 0.95f),
    };
    CpuFogParams.LightScales = core::Vec4{
        Fog.SunScatterScale,
        Fog.LocalLightScatterScale,
        HistoryValid ? std::clamp(Fog.TemporalBlend, 0.0f, 0.98f) : 0.0f,
        HistoryValid ? 1.0f : 0.0f,
    };
    CpuFogParams.AmbientAndJitter =
        core::Vec4{Fog.AmbientRadiance, (Fog.TemporalBlend > 0.0f) ? HaltonSequence(JitterIndex, 2u) : 0.5f};
    CpuFogParams.BeamSteps = std::clamp(Fog.BeamSteps, 4u, 128u);
    CpuFogParams.Flags = static_cast<u32>(Fog.BeamMethod) & 3u;
    if (Fog.StableFroxels) {
        CpuFogParams.Flags |= FogFlagStableFroxels;
        if (Fog.TemporalBlend > 0.0f) {
            CpuFogParams.Flags |= FogFlagXyJitter;
        }
    }
    CpuFogParams.FrameIndex = static_cast<u32>(TemporalFrame() & 0xFFFFFFFFULL);
    if (!FogParamsRing.Ensure(RhiDevice, sizeof(GpuFogParams), "FogParams")) {
        return false;
    }
    FogParamsRing.Upload(RhiDevice, RingSlot, &CpuFogParams, sizeof(GpuFogParams));

    FogCurrentIndex = static_cast<u32>(RenderedFrames % 2ULL);
    FogHistoryGrid = {GridX, GridY, GridZ};
    FogHistoryDepthParams = DepthParams;
    FogActive = true;
    return true;
}

void Renderer::ImplState::AddVolumetricFogPasses(FrameState& F) {
    u32& RingSlot = F.RingSlot;
    u32& ViewW = F.ViewW;
    u32& ViewH = F.ViewH;
    RenderGraphTextureHandle& RenderGraphViewportDepth = F.RenderGraphViewportDepth;
    RenderGraphBufferHandle& RenderGraphGlobals = F.RenderGraphGlobals;
    RenderGraphTextureHandle& RenderGraphHdrColor = F.RenderGraphHdrColor;
    RenderGraphTextureHandle& RenderGraphShadowArray = F.RenderGraphShadowArray;
    RenderGraphTextureHandle& RenderGraphLocalShadowAtlas = F.RenderGraphLocalShadowAtlas;

    // Pass 7d (Optional): volumetric fog. Froxel in-scatter -> front-to-back integration -> blended over the
    // HDR color with ray-marched spot beams. Runs before TAA so the temporal resolve also smooths the march noise.
    const u32 FogDepthBindless = ViewportCompositionMode ? ViewportDepthBindless : SceneDepthBindless;
    if (FogActive && FogDepthBindless != rhi::Device::InvalidBindlessIndex) {
        const u32 CurrentIndex = FogCurrentIndex;
        const u32 PreviousIndex = 1u - CurrentIndex;
        const RenderGraphBufferHandle RenderGraphFogCurrent =
            Graph.ImportBuffer("FogScatterCurrent", FogScatter[CurrentIndex], FogScatterStates[CurrentIndex]);
        const RenderGraphBufferHandle RenderGraphFogPrevious =
            Graph.ImportBuffer("FogScatterPrevious", FogScatter[PreviousIndex], FogScatterStates[PreviousIndex]);
        const RenderGraphBufferHandle RenderGraphFogIntegrated =
            Graph.ImportBuffer("FogIntegrated", this->FogIntegrated, FogIntegratedState);
        const RenderGraphBufferHandle RenderGraphFogParams =
            Graph.ImportBuffer("FogParams", FogParamsRing.Buffers[RingSlot], rhi::ResourceState::ShaderRead);
        const GpuFogParams& FogParams = CpuFogParams;
        VolumetricPushConstants FogPush{};
        FogPush.GlobalsBufferBindless = GlobalsBindless[RingSlot];
        FogPush.FogParamsBindless = FogParamsRing.Bindless[RingSlot];
        FogPush.ScatterCurrentBindless = FogScatterBindless[CurrentIndex];
        FogPush.ScatterPreviousBindless = FogScatterBindless[PreviousIndex];
        FogPush.IntegratedBindless = FogIntegratedBindless;
        FogPush.DepthTextureBindless = FogDepthBindless;
        const bool StableFroxels = (FogParams.Flags & FogFlagStableFroxels) != 0u;
        FogPush.RawBindless = StableFroxels ? FogRawBindless : rhi::Device::InvalidBindlessIndex;
        const RenderGraphBufferHandle RenderGraphFogRaw =
            StableFroxels ? Graph.ImportBuffer("FogRaw", this->FogRaw, FogRawState) : RenderGraphBufferHandle{};
        const u32 GridX = FogParams.GridX;
        const u32 GridY = FogParams.GridY;
        const u32 GridZ = FogParams.GridZ;

        Graph.AddPass(
            "FogInjectPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.ReadBuffer(RenderGraphGlobals, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RenderGraphFogParams, rhi::ResourceState::ShaderRead);
                Builder.ReadTexture(RenderGraphShadowArray, rhi::ResourceState::ShaderRead);
                if (RenderGraphLocalShadowAtlas.IsValid()) {
                    Builder.ReadTexture(RenderGraphLocalShadowAtlas, rhi::ResourceState::ShaderRead);
                }
                if (StableFroxels) {
                    Builder.WriteBuffer(RenderGraphFogRaw, rhi::ResourceState::StorageReadWrite);
                } else {
                    Builder.ReadBuffer(RenderGraphFogPrevious, rhi::ResourceState::ShaderRead);
                    Builder.WriteBuffer(RenderGraphFogCurrent, rhi::ResourceState::StorageReadWrite);
                }
            },
            [this, FogPush, GridX, GridY, GridZ](rhi::CommandList& PassCommand) {
                PassCommand.BindComputePipeline(Pipelines.FogInjectPipeline);
                PassCommand.PushComputeConstants(Pipelines.FogInjectPipeline, &FogPush, sizeof(FogPush), 0);
                PassCommand.Dispatch((GridX + 7u) / 8u, (GridY + 7u) / 8u, GridZ);
            }
        );
        // StableFroxels: blend the reprojected history, clamped to the raw neighborhood, into the current froxels.
        if (StableFroxels) {
            Graph.AddPass(
                "FogTemporalPass",
                [&](RenderGraph::PassBuilder& Builder) {
                    Builder.ReadBuffer(RenderGraphGlobals, rhi::ResourceState::ShaderRead);
                    Builder.ReadBuffer(RenderGraphFogParams, rhi::ResourceState::ShaderRead);
                    Builder.ReadBuffer(RenderGraphFogRaw, rhi::ResourceState::ShaderRead);
                    Builder.ReadBuffer(RenderGraphFogPrevious, rhi::ResourceState::ShaderRead);
                    Builder.WriteBuffer(RenderGraphFogCurrent, rhi::ResourceState::StorageReadWrite);
                },
                [this, FogPush, GridX, GridY, GridZ](rhi::CommandList& PassCommand) {
                    PassCommand.BindComputePipeline(Pipelines.FogTemporalPipeline);
                    PassCommand.PushComputeConstants(Pipelines.FogTemporalPipeline, &FogPush, sizeof(FogPush), 0);
                    PassCommand.Dispatch((GridX + 7u) / 8u, (GridY + 7u) / 8u, GridZ);
                }
            );
            FogRawState = rhi::ResourceState::ShaderRead;
        }
        Graph.AddPass(
            "FogIntegratePass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.ReadBuffer(RenderGraphFogParams, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RenderGraphFogCurrent, rhi::ResourceState::ShaderRead);
                Builder.WriteBuffer(RenderGraphFogIntegrated, rhi::ResourceState::StorageReadWrite);
            },
            [this, FogPush, GridX, GridY](rhi::CommandList& PassCommand) {
                PassCommand.BindComputePipeline(Pipelines.FogIntegratePipeline);
                PassCommand.PushComputeConstants(Pipelines.FogIntegratePipeline, &FogPush, sizeof(FogPush), 0);
                PassCommand.Dispatch((GridX + 7u) / 8u, (GridY + 7u) / 8u, 1u);
            }
        );
        Graph.AddPass(
            "FogApplyPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteColor(RenderGraphHdrColor, false);
                Builder.ReadTexture(RenderGraphViewportDepth, rhi::ResourceState::ShaderRead);
                Builder.ReadTexture(RenderGraphShadowArray, rhi::ResourceState::ShaderRead);
                if (RenderGraphLocalShadowAtlas.IsValid()) {
                    Builder.ReadTexture(RenderGraphLocalShadowAtlas, rhi::ResourceState::ShaderRead);
                }
                Builder.ReadBuffer(RenderGraphGlobals, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RenderGraphFogParams, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RenderGraphFogIntegrated, rhi::ResourceState::ShaderRead);
            },
            [this, FogPush, ViewW, ViewH](rhi::CommandList& PassCommand) {
                PassCommand.SetViewportAndScissor(ViewW, ViewH, false);
                PassCommand.BindGraphicsPipeline(Pipelines.FogApplyPipeline);
                PassCommand.PushConstants(Pipelines.FogApplyPipeline, &FogPush, sizeof(FogPush), 0);
                PassCommand.Draw(3, 1, 0, 0);
                ++LastStats.DrawCalls;
            }
        );
        FogScatterStates[CurrentIndex] = rhi::ResourceState::ShaderRead;
        FogScatterStates[PreviousIndex] = rhi::ResourceState::ShaderRead;
        FogIntegratedState = rhi::ResourceState::ShaderRead;
        FogHistoryValid = true;
        LastStats.VolumetricFroxels = GridX * GridY * GridZ;
        LastStats.VolumetricBeams = FogParams.BeamCount;
    } else {
        FogHistoryValid = false;
    }
}

}  // namespace plana::render
