#include "RendererState.h"

namespace plana::render {

bool Renderer::ImplState::EnsureFogVolume(usize Cells) {
    if (Cells <= VolumetricFog.FogVolumeCells && VolumetricFog.FogIntegrated.IsValid()) {
        return true;
    }
    PLANA_PROFILE_SCOPE("Renderer::EnsureFogVolume");
    if (VolumetricFog.FogIntegrated.IsValid()) {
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
        ReleaseBuffer(VolumetricFog.FogScatter[Index], VolumetricFog.FogScatterBindless[Index]);
    }
    ReleaseBuffer(VolumetricFog.FogIntegrated, VolumetricFog.FogIntegratedBindless);
    ReleaseBuffer(VolumetricFog.FogRaw, VolumetricFog.FogRawBindless);
    VolumetricFog.FogVolumeCells = 0;
    VolumetricFog.FogHistoryValid = false;
    if (!CreateBuffer(VolumetricFog.FogScatter[0], VolumetricFog.FogScatterBindless[0], "FogScatter0") ||
        !CreateBuffer(VolumetricFog.FogScatter[1], VolumetricFog.FogScatterBindless[1], "FogScatter1") ||
        !CreateBuffer(VolumetricFog.FogIntegrated, VolumetricFog.FogIntegratedBindless, "FogIntegrated") ||
        !CreateBuffer(VolumetricFog.FogRaw, VolumetricFog.FogRawBindless, "FogRaw")) {
        return false;
    }
    VolumetricFog.FogScatterStates = {rhi::ResourceState::Undefined, rhi::ResourceState::Undefined};
    VolumetricFog.FogIntegratedState = rhi::ResourceState::Undefined;
    VolumetricFog.FogRawState = rhi::ResourceState::Undefined;
    VolumetricFog.FogVolumeCells = Cells;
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
    if (Signature.size() == VolumetricFog.FogLightSignature.size()) {
        f32 Diff = 0.0f;
        f32 Total = 0.0f;
        for (usize Index = 0; Index < Signature.size(); ++Index) {
            Diff += std::abs(Signature[Index] - VolumetricFog.FogLightSignature[Index]);
            Total += std::max(Signature[Index], VolumetricFog.FogLightSignature[Index]);
        }
        Change = (Total > 1e-6f) ? (Diff / Total) : 0.0f;
    }
    VolumetricFog.FogLightSignature = std::move(Signature);
    return Change;
}

bool Renderer::ImplState::PrepareVolumetrics(const CameraData& Camera, u32 RingSlot, u32 ViewW, u32 ViewH) {
    VolumetricFog.FogActive = false;
    const RenderVolumetricSettings& Fog = ActiveScene.Volumetrics;
    if (!Fog.Enabled || IsRawVisualizationMode(ActiveScene.PostProcess.VisualizationMode)) {
        VolumetricFog.FogHistoryValid = false;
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
    const bool SameLayout = VolumetricFog.FogHistoryGrid == std::array<u32, 3>{GridX, GridY, GridZ} &&
        VolumetricFog.FogHistoryDepthParams == DepthParams;
    bool HistoryValid =
        VolumetricFog.FogHistoryValid && SameLayout && CameraHistory.HasPreviousCamera && Fog.TemporalBlend > 0.0f;
    // StableFroxels: a light switched, flashed or dimmed this frame (a stage cue) drops the history outright.
    // The neighborhood clamp alone leaves a tail where the beam's spatial gradient widens the clamp box.
    const f32 LightChange = FogLightChange(Fog);
    if (Fog.StableFroxels && LightChange > FogLightResetThreshold) {
        HistoryValid = false;
    }

    const glm::dvec3 OriginDelta(
        Camera.WorldOrigin.X - CameraHistory.PreviousCameraOrigin.X,
        Camera.WorldOrigin.Y - CameraHistory.PreviousCameraOrigin.Y,
        Camera.WorldOrigin.Z - CameraHistory.PreviousCameraOrigin.Z
    );
    const u32 JitterIndex = static_cast<u32>((TemporalFrame() % 16ULL) + 1ULL);
    VolumetricFog.CpuFogParams.ViewToCameraRelative = glm::inverse(Camera.ComputeCameraRelativeView());
    VolumetricFog.CpuFogParams.PreviousViewProjFromCurrent =
        CameraHistory.PreviousUnjitteredViewProj * glm::translate(core::Mat4{1.0f}, core::Vec3(OriginDelta));
    VolumetricFog.CpuFogParams.GridX = GridX;
    VolumetricFog.CpuFogParams.GridY = GridY;
    VolumetricFog.CpuFogParams.GridZ = GridZ;
    VolumetricFog.CpuFogParams.TilePixels = Tile;
    VolumetricFog.CpuFogParams.DepthParams = DepthParams;
    VolumetricFog.CpuFogParams.AlbedoAndDensity = core::Vec4{Fog.Albedo, Fog.Density};
    VolumetricFog.CpuFogParams.HeightFog = core::Vec4{
        Fog.HeightDensity,
        static_cast<f32>(Fog.HeightBaseY - Camera.WorldOrigin.Y),
        Fog.HeightFalloff,
        std::clamp(Fog.Anisotropy, -0.95f, 0.95f),
    };
    VolumetricFog.CpuFogParams.LightScales = core::Vec4{
        Fog.SunScatterScale,
        Fog.LocalLightScatterScale,
        HistoryValid ? std::clamp(Fog.TemporalBlend, 0.0f, 0.98f) : 0.0f,
        HistoryValid ? 1.0f : 0.0f,
    };
    VolumetricFog.CpuFogParams.AmbientAndJitter =
        core::Vec4{Fog.AmbientRadiance, (Fog.TemporalBlend > 0.0f) ? HaltonSequence(JitterIndex, 2u) : 0.5f};
    VolumetricFog.CpuFogParams.BeamSteps = std::clamp(Fog.BeamSteps, 4u, 128u);
    VolumetricFog.CpuFogParams.Flags = static_cast<u32>(Fog.BeamMethod) & 3u;
    if (Fog.StableFroxels) {
        VolumetricFog.CpuFogParams.Flags |= FogFlagStableFroxels;
        if (Fog.TemporalBlend > 0.0f) {
            VolumetricFog.CpuFogParams.Flags |= FogFlagXyJitter;
        }
    }
    VolumetricFog.CpuFogParams.FrameIndex = static_cast<u32>(TemporalFrame() & 0xFFFFFFFFULL);
    if (!VolumetricFog.FogParamsRing.Ensure(RhiDevice, sizeof(GpuFogParams), "FogParams")) {
        return false;
    }
    VolumetricFog.FogParamsRing.Upload(RhiDevice, RingSlot, &VolumetricFog.CpuFogParams, sizeof(GpuFogParams));

    VolumetricFog.FogCurrentIndex = static_cast<u32>(RenderedFrames % 2ULL);
    VolumetricFog.FogHistoryGrid = {GridX, GridY, GridZ};
    VolumetricFog.FogHistoryDepthParams = DepthParams;
    VolumetricFog.FogActive = true;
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
    const u32 FogDepthBindless = ViewportCompositionMode ? Targets.ViewportDepthBindless : Targets.SceneDepthBindless;
    if (VolumetricFog.FogActive && FogDepthBindless != rhi::Device::InvalidBindlessIndex) {
        const u32 CurrentIndex = VolumetricFog.FogCurrentIndex;
        const u32 PreviousIndex = 1u - CurrentIndex;
        const RenderGraphBufferHandle RenderGraphFogCurrent = Graph.ImportBuffer(
            "FogScatterCurrent",
            VolumetricFog.FogScatter[CurrentIndex],
            VolumetricFog.FogScatterStates[CurrentIndex]
        );
        const RenderGraphBufferHandle RenderGraphFogPrevious = Graph.ImportBuffer(
            "FogScatterPrevious",
            VolumetricFog.FogScatter[PreviousIndex],
            VolumetricFog.FogScatterStates[PreviousIndex]
        );
        const RenderGraphBufferHandle RenderGraphFogIntegrated =
            Graph.ImportBuffer("FogIntegrated", VolumetricFog.FogIntegrated, VolumetricFog.FogIntegratedState);
        const RenderGraphBufferHandle RenderGraphFogParams = Graph.ImportBuffer(
            "FogParams",
            VolumetricFog.FogParamsRing.Buffers[RingSlot],
            rhi::ResourceState::ShaderRead
        );
        const GpuFogParams& FogParams = VolumetricFog.CpuFogParams;
        VolumetricPushConstants FogPush{};
        FogPush.GlobalsBufferBindless = FrameBuffers.GlobalsBindless[RingSlot];
        FogPush.FogParamsBindless = VolumetricFog.FogParamsRing.Bindless[RingSlot];
        FogPush.ScatterCurrentBindless = VolumetricFog.FogScatterBindless[CurrentIndex];
        FogPush.ScatterPreviousBindless = VolumetricFog.FogScatterBindless[PreviousIndex];
        FogPush.IntegratedBindless = VolumetricFog.FogIntegratedBindless;
        FogPush.DepthTextureBindless = FogDepthBindless;
        const bool StableFroxels = (FogParams.Flags & FogFlagStableFroxels) != 0u;
        FogPush.RawBindless = StableFroxels ? VolumetricFog.FogRawBindless : rhi::Device::InvalidBindlessIndex;
        const RenderGraphBufferHandle RenderGraphFogRaw = StableFroxels
            ? Graph.ImportBuffer("FogRaw", VolumetricFog.FogRaw, VolumetricFog.FogRawState)
            : RenderGraphBufferHandle{};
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
            VolumetricFog.FogRawState = rhi::ResourceState::ShaderRead;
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
        VolumetricFog.FogScatterStates[CurrentIndex] = rhi::ResourceState::ShaderRead;
        VolumetricFog.FogScatterStates[PreviousIndex] = rhi::ResourceState::ShaderRead;
        VolumetricFog.FogIntegratedState = rhi::ResourceState::ShaderRead;
        VolumetricFog.FogHistoryValid = true;
        LastStats.VolumetricFroxels = GridX * GridY * GridZ;
        LastStats.VolumetricBeams = FogParams.BeamCount;
    } else {
        VolumetricFog.FogHistoryValid = false;
    }
}

}  // namespace plana::render
