#include "RendererState.h"

namespace plana::render {

bool Renderer::ImplState::EnsureFogVolume(usize Cells) {
    const usize SizeBytes = Cells * sizeof(core::Vec4);
    if (VolumetricFog.FogIntegrated.GetSizeBytes() < SizeBytes) {
        VolumetricFog.FogHistoryValid = false;
    }
    return EnsureStorageBuffer(VolumetricFog.FogScatter[0], SizeBytes, "FogScatter0") &&
        EnsureStorageBuffer(VolumetricFog.FogScatter[1], SizeBytes, "FogScatter1") &&
        EnsureStorageBuffer(VolumetricFog.FogRaw, SizeBytes, "FogRaw") &&
        EnsureStorageBuffer(VolumetricFog.FogIntegrated, SizeBytes, "FogIntegrated");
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
    if (!Fog.Enabled || Camera.Orthographic || IsRawVisualizationMode(ActiveScene.PostProcess.VisualizationMode)) {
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
    const f32 LightChange = FogLightChange(Fog);
    if (LightChange > FogLightResetThreshold) {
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
    VolumetricFog.CpuFogParams.AlbedoAndDensity = core::Vec4{Fog.Albedo, Fog.DensityPerM};
    VolumetricFog.CpuFogParams.HeightFog = core::Vec4{
        Fog.HeightDensityPerM,
        static_cast<f32>(Fog.BaseHeightM - Camera.WorldOrigin.Y),
        Fog.HeightFalloffPerM,
        Fog.Anisotropy,
    };
    VolumetricFog.CpuFogParams.LightScales = core::Vec4{
        Fog.SunScatterScale,
        Fog.LocalLightScatterScale,
        HistoryValid ? Fog.TemporalBlend : 0.0f,
        HistoryValid ? 1.0f : 0.0f,
    };
    VolumetricFog.CpuFogParams.AmbientAndJitter =
        core::Vec4{Fog.AmbientRadianceNits, (Fog.TemporalBlend > 0.0f) ? HaltonSequence(JitterIndex, 2u) : 0.5f};
    VolumetricFog.CpuFogParams.BeamSteps = std::clamp(Fog.BeamSteps, 4u, 128u);
    VolumetricFog.CpuFogParams.Flags = static_cast<u32>(Fog.BeamMethod) & 3u;
    if (Fog.TemporalBlend > 0.0f) {
        VolumetricFog.CpuFogParams.Flags |= FogFlagXyJitter;
    }
    const RenderAdvancedSettings& Advanced = ActiveScene.PostProcess.Advanced;
    VolumetricFog.CpuFogParams.HistoryClampScale = Advanced.FogHistoryClampScale;
    VolumetricFog.CpuFogParams.BeamShadowSegments = std::clamp(Advanced.FogBeamShadowSegments, 1u, 32u);
    VolumetricFog.CpuFogParams.BeamShadowTaps = std::clamp(Advanced.FogBeamShadowTaps, 1u, 16u);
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

    if (VolumetricFog.FogActive) {
        GraphBuffer& ScatterCurrent = VolumetricFog.FogScatter[VolumetricFog.FogCurrentIndex];
        GraphBuffer& ScatterPrevious = VolumetricFog.FogScatter[1u - VolumetricFog.FogCurrentIndex];
        const GpuFogParams& FogParams = VolumetricFog.CpuFogParams;
        VolumetricPushConstants Shared{};
        Shared.GlobalsBufferBindless = FrameBuffers.GlobalsBindless[RingSlot];
        Shared.FogParamsBindless = VolumetricFog.FogParamsRing.Bindless[RingSlot];
        const u32 GridX = FogParams.GridX;
        const u32 GridY = FogParams.GridY;
        const u32 GridZ = FogParams.GridZ;

        Graph.AddPass(
            "FogInjectPass",
            [&](RenderGraph::PassBuilder& Builder) {
                VolumetricPushConstants Push = Shared;
                Builder.ReadTexture(Shadows.ShadowArray);
                if (F.LocalShadowAtlas != nullptr) {
                    Builder.ReadTexture(*F.LocalShadowAtlas);
                }
                Push.RawBindless = Builder.WriteBuffer(VolumetricFog.FogRaw);
                return Push;
            },
            [this, GridX, GridY, GridZ](rhi::CommandList& PassCommand, const VolumetricPushConstants& Push) {
                PassCommand.BindComputePipeline(Pipelines.FogInjectPipeline);
                PassCommand.PushComputeConstants(Pipelines.FogInjectPipeline, &Push, sizeof(Push), 0);
                PassCommand.Dispatch((GridX + 7u) / 8u, (GridY + 7u) / 8u, GridZ);
            }
        );
        Graph.AddPass(
            "FogTemporalPass",
            [&](RenderGraph::PassBuilder& Builder) {
                VolumetricPushConstants Push = Shared;
                Push.RawBindless = Builder.ReadBuffer(VolumetricFog.FogRaw);
                Push.ScatterPreviousBindless = Builder.ReadBuffer(ScatterPrevious);
                Push.ScatterCurrentBindless = Builder.WriteBuffer(ScatterCurrent);
                return Push;
            },
            [this, GridX, GridY, GridZ](rhi::CommandList& PassCommand, const VolumetricPushConstants& Push) {
                PassCommand.BindComputePipeline(Pipelines.FogTemporalPipeline);
                PassCommand.PushComputeConstants(Pipelines.FogTemporalPipeline, &Push, sizeof(Push), 0);
                PassCommand.Dispatch((GridX + 7u) / 8u, (GridY + 7u) / 8u, GridZ);
            }
        );
        Graph.AddPass(
            "FogIntegratePass",
            [&](RenderGraph::PassBuilder& Builder) {
                VolumetricPushConstants Push = Shared;
                Push.ScatterCurrentBindless = Builder.ReadBuffer(ScatterCurrent);
                Push.IntegratedBindless = Builder.WriteBuffer(VolumetricFog.FogIntegrated);
                return Push;
            },
            [this, GridX, GridY](rhi::CommandList& PassCommand, const VolumetricPushConstants& Push) {
                PassCommand.BindComputePipeline(Pipelines.FogIntegratePipeline);
                PassCommand.PushComputeConstants(Pipelines.FogIntegratePipeline, &Push, sizeof(Push), 0);
                PassCommand.Dispatch((GridX + 7u) / 8u, (GridY + 7u) / 8u, 1u);
            }
        );
        Graph.AddPass(
            "FogApplyPass",
            [&](RenderGraph::PassBuilder& Builder) {
                VolumetricPushConstants Push = Shared;
                Builder.WriteOverColor(Targets.HdrSceneColor);
                Push.DepthTextureBindless = Builder.ReadTexture(*F.ViewportDepth);
                Builder.ReadTexture(Shadows.ShadowArray);
                if (F.LocalShadowAtlas != nullptr) {
                    Builder.ReadTexture(*F.LocalShadowAtlas);
                }
                Push.IntegratedBindless = Builder.ReadBuffer(VolumetricFog.FogIntegrated);
                return Push;
            },
            [this, ViewW, ViewH](rhi::CommandList& PassCommand, const VolumetricPushConstants& Push) {
                PassCommand.SetFullscreenViewport(ViewW, ViewH);
                PassCommand.BindGraphicsPipeline(Pipelines.FogApplyPipeline);
                PassCommand.PushConstants(Pipelines.FogApplyPipeline, &Push, sizeof(Push), 0);
                PassCommand.Draw(3, 1, 0, 0);
                ++LastStats.DrawCalls;
            }
        );
        VolumetricFog.FogHistoryValid = true;
        LastStats.VolumetricFroxels = GridX * GridY * GridZ;
        LastStats.VolumetricBeams = FogParams.BeamCount;
    } else {
        VolumetricFog.FogHistoryValid = false;
    }
}

}  // namespace plana::render
