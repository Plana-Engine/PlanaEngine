#include "RendererState.h"

namespace plana::render {

namespace {

constexpr f32 WeatherFroxelRangeM = 160.0f;
constexpr f32 WeatherCeilingM = 400.0f;
constexpr core::Vec3 FogDropAlbedo{0.98f, 0.98f, 0.98f};
constexpr core::Vec3 BlownSandAlbedo{0.86f, 0.66f, 0.42f};
constexpr f32 CalmUnevenness = 0.35f;
constexpr f32 GustyUnevenness = 0.9f;
constexpr f32 GustyWindMps = 9.0f;

}  // namespace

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
        std::max(Luma(ActiveScene.Environment.SunColor) * ActiveScene.Environment.GetSunIntensityBelowClouds(), 0.0f) *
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

bool Renderer::ImplState::IsAirVisible(const CameraData& Camera) const {
    return Ibl.TablesRadiusKm && !Camera.Orthographic &&
        !IsRawVisualizationMode(ActiveScene.PostProcess.VisualizationMode);
}

bool Renderer::ImplState::PrepareVolumetrics(const CameraData& Camera, u32 RingSlot, u32 ViewW, u32 ViewH) {
    VolumetricFog.FogActive = false;
    const RenderVolumetricSettings& Fog = ActiveScene.Volumetrics;
    const RenderWeatherSettings& Air = ActiveScene.Weather;
    const f32 WeatherDensityPerM = Air.GetAirDensityPerM();
    if ((!Fog.Enabled && WeatherDensityPerM <= 0.0f) || Camera.Orthographic ||
        IsRawVisualizationMode(ActiveScene.PostProcess.VisualizationMode)) {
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
    const f32 FroxelRangeM =
        WeatherDensityPerM > 0.0f ? std::max(Fog.MaxDistanceM, WeatherFroxelRangeM) : Fog.MaxDistanceM;
    const f32 Far = std::max(std::min(FroxelRangeM, Camera.FarPlane), Near * 2.0f);
    const core::Vec4 DepthParams{Near, Far, std::log1p(Far / FogEvenDepthM), FogEvenDepthM};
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
    VolumetricFog.CpuFogParams.AlbedoAndDensity = core::Vec4{Fog.Albedo, Fog.Enabled ? Fog.DensityPerM : 0.0f};
    VolumetricFog.CpuFogParams.HeightFog = core::Vec4{
        Fog.Enabled ? Fog.HeightDensityPerM : 0.0f,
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
    VolumetricFog.CpuFogParams.AmbientAndJitter = core::Vec4{
        Fog.AmbientRadianceNits * ActiveScene.Environment.GetDaylightBelowClouds(),
        (Fog.TemporalBlend > 0.0f) ? HaltonSequence(JitterIndex, 2u) : 0.5f
    };
    if (WeatherDensityPerM > 0.0f) {
        const f32 Gustiness = std::min(glm::length(Air.WindVelocityMps) / GustyWindMps, 1.0f);
        const f32 DustShare = Air.DustDensityPerM / WeatherDensityPerM;
        VolumetricFog.CpuFogParams.WeatherAlbedoAndDensity =
            core::Vec4{glm::mix(FogDropAlbedo, BlownSandAlbedo, DustShare), WeatherDensityPerM};
        VolumetricFog.CpuFogParams.WeatherTravelM =
            core::Vec4{Air.AirTravelM, glm::mix(CalmUnevenness, GustyUnevenness, Gustiness)};
        VolumetricFog.CpuFogParams.WeatherCeilingM = WeatherCeilingM;
    } else {
        VolumetricFog.CpuFogParams.WeatherAlbedoAndDensity = core::Vec4{0.0f};
    }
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
    if (!VolumetricFog.FogParamsRing
             .Upload(RhiDevice, RingSlot, std::as_bytes(std::span(&VolumetricFog.CpuFogParams, 1u)))) {
        return false;
    }

    VolumetricFog.FogCurrentIndex = static_cast<u32>(RenderedFrames % 2ULL);
    VolumetricFog.FogHistoryGrid = {GridX, GridY, GridZ};
    VolumetricFog.FogHistoryDepthParams = DepthParams;
    VolumetricFog.FogActive = true;
    return true;
}

void Renderer::ImplState::AddVolumetricFogPasses(FrameState& F) {
    VolumetricFog.FogHistoryValid = VolumetricFog.FogActive;
    if (!VolumetricFog.FogActive) {
        return;
    }
    GraphBuffer& ScatterCurrent = VolumetricFog.FogScatter[VolumetricFog.FogCurrentIndex];
    GraphBuffer& ScatterPrevious = VolumetricFog.FogScatter[1u - VolumetricFog.FogCurrentIndex];
    const GpuFogParams& FogParams = VolumetricFog.CpuFogParams;
    VolumetricPushConstants Shared{};
    Shared.GlobalsBufferBindless = FrameBuffers.Globals.GetBindlessIndex(F.RingSlot);
    Shared.FogParamsBindless = VolumetricFog.FogParamsRing.GetBindlessIndex(F.RingSlot);
    const u32 GridX = FogParams.GridX;
    const u32 GridY = FogParams.GridY;
    const u32 GridZ = FogParams.GridZ;

    AddComputePass(
        "FogInjectPass",
        Pipelines.FogInjectPipeline,
        core::UVec3{(GridX + 7u) / 8u, (GridY + 7u) / 8u, GridZ},
        [&](RenderGraph::PassBuilder& Builder) {
            VolumetricPushConstants Push = Shared;
            ReadShadowMaps(F, Builder);
            ReadSkyCover(Builder);
            ReadProbeGi(Builder);
            Push.RawBindless = Builder.WriteBuffer(VolumetricFog.FogRaw);
            return Push;
        }
    );
    AddComputePass(
        "FogTemporalPass",
        Pipelines.FogTemporalPipeline,
        core::UVec3{(GridX + 7u) / 8u, (GridY + 7u) / 8u, GridZ},
        [&](RenderGraph::PassBuilder& Builder) {
            VolumetricPushConstants Push = Shared;
            Push.RawBindless = Builder.ReadBuffer(VolumetricFog.FogRaw);
            Push.ScatterPreviousBindless = Builder.ReadBuffer(ScatterPrevious);
            Push.ScatterCurrentBindless = Builder.WriteBuffer(ScatterCurrent);
            return Push;
        }
    );
    AddComputePass(
        "FogIntegratePass",
        Pipelines.FogIntegratePipeline,
        core::UVec3{(GridX + 7u) / 8u, (GridY + 7u) / 8u, 1u},
        [&](RenderGraph::PassBuilder& Builder) {
            VolumetricPushConstants Push = Shared;
            Push.ScatterCurrentBindless = Builder.ReadBuffer(ScatterCurrent);
            Push.IntegratedBindless = Builder.WriteBuffer(VolumetricFog.FogIntegrated);
            return Push;
        }
    );
    LastStats.VolumetricFroxels = GridX * GridY * GridZ;
    LastStats.VolumetricBeams = FogParams.BeamCount;
}

void Renderer::ImplState::AddFogAndAirPass(FrameState& F) {
    if (!VolumetricFog.FogActive && !IsAirVisible(F.Camera)) {
        return;
    }
    AddFullscreenPass(
        "FogApplyPass",
        Pipelines.FogApplyPipeline,
        F.ViewW,
        F.ViewH,
        [&](RenderGraph::PassBuilder& Builder) {
            VolumetricPushConstants Push{};
            Push.GlobalsBufferBindless = FrameBuffers.Globals.GetBindlessIndex(F.RingSlot);
            Builder.WriteOverColor(Targets.HdrSceneColor);
            Push.DepthTextureBindless = Builder.ReadTexture(*F.ViewportDepth);
            if (VolumetricFog.FogActive) {
                Push.FogParamsBindless = VolumetricFog.FogParamsRing.GetBindlessIndex(F.RingSlot);
                ReadShadowMaps(F, Builder);
                Push.IntegratedBindless = Builder.ReadBuffer(VolumetricFog.FogIntegrated);
            }
            return Push;
        }
    );
}

}  // namespace plana::render
