#include "RendererState.h"

namespace plana::render {

core::Vec4 Renderer::ImplState::MakeCookieRightAndTexture(const RenderLocalLight& Light, const core::Vec3& Direction) {
    const core::Vec3 Across = Light.Right - Direction * glm::dot(Light.Right, Direction);
    const f32 LengthSquared = glm::dot(Across, Across);
    const core::Vec3 Right = (LengthSquared > 1e-8f) ? Across / std::sqrt(LengthSquared) : core::Axis::Right;
    return core::Vec4{Right, ResolveTextureSlot(Light.CookieTexturePath)};
}

f32 Renderer::ImplState::ResolveTextureSlot(const std::string& TexturePath) {
    u32 Texture = rhi::Device::InvalidBindlessIndex;
    if (!TexturePath.empty() && Assets != nullptr) {
        Texture = AssetCache.ResolveTexture(*Assets, TexturePath, true);
    }
    return Texture == rhi::Device::InvalidBindlessIndex ? 0.0f : static_cast<f32>(Texture + 1u);
}

void Renderer::ImplState::MarkBeamLights(const CameraData& Camera) {
    VolumetricFog.CpuFogParams.BeamCount = 0;
    const RenderVolumetricSettings& Fog = ActiveScene.Volumetrics;
    if (!Fog.Enabled || !Fog.SpotBeamsEnabled || Fog.BeamMaxLights == 0u) {
        return;
    }
    const std::vector<RenderLocalLight>& Lights = ActiveScene.LocalLights;
    VolumetricFog.BeamCandidates.clear();
    for (u32 Index = 0; Index < static_cast<u32>(Lights.size()); ++Index) {
        const RenderLocalLight& Light = Lights[Index];
        if (Light.Type != RenderLocalLightType::Spot || Light.VolumetricScale <= 0.0f ||
            !IsLightSphereInFrustum(Index, Camera)) {
            continue;
        }
        const f32 Distance =
            std::max(glm::length(core::Vec3(LightClusters.CpuLocalLights[Index].PositionAndRange)), 0.5f);
        VolumetricFog.BeamCandidates.push_back(
            LocalShadowCandidate{.LightIndex = Index, .Priority = std::max(Light.RangeM, 0.01f) / Distance}
        );
    }
    std::ranges::stable_sort(
        VolumetricFog.BeamCandidates,
        [](const LocalShadowCandidate& Lhs, const LocalShadowCandidate& Rhs) {
            return Lhs.Priority > Rhs.Priority;
        }
    );
    const u32 MaxBeams =
        std::min<u32>(Fog.BeamMaxLights, 4u * static_cast<u32>(VolumetricFog.CpuFogParams.BeamLightIndices.size()));
    for (const LocalShadowCandidate& Candidate : VolumetricFog.BeamCandidates) {
        if (VolumetricFog.CpuFogParams.BeamCount >= MaxBeams) {
            break;
        }
        LightClusters.CpuLocalLights[Candidate.LightIndex].RadianceAndType.w = LocalLightSpotBeam;
        const u32 Beam = VolumetricFog.CpuFogParams.BeamCount++;
        VolumetricFog.CpuFogParams.BeamLightIndices[Beam / 4u][static_cast<i32>(Beam % 4u)] = Candidate.LightIndex;
    }
}

void Renderer::ImplState::AppendLocalLight(
    const RenderLocalLight& Light,
    const CameraData& Camera,
    const core::Mat4& View
) {
    const core::Vec3 Position = Light.WorldPosition.ToCameraRelative(Camera.WorldOrigin);
    const f32 Range = std::max(Light.RangeM, 0.01f);
    const core::Vec3 Radiance = Light.Color * std::max(Light.Intensity, 0.0f);
    const f32 LengthSquared = glm::dot(Light.Direction, Light.Direction);
    const core::Vec3 Direction =
        (LengthSquared > 1e-8f) ? (Light.Direction / std::sqrt(LengthSquared)) : core::Axis::Forward;

    GpuLocalLight Gpu{};
    Gpu.PositionAndRange = core::Vec4{Position, Range};
    Gpu.RadianceAndType = core::Vec4{Radiance, LocalLightPoint};
    Gpu.DirectionAndCosOuter = core::Vec4{Direction, -1.0f};
    Gpu.SpotParams = core::Vec4{1.0f, 0.5f, Light.VolumetricScale, -1.0f};
    Gpu.CookieRightAndTexture = core::Vec4{1.0f, 0.0f, 0.0f, 0.0f};
    Gpu.RectSizeAndSource.w = Light.SourceAreaM2;
    LightClusterSphere Sphere{.ViewCenter = Position, .Radius = Range};
    if (Light.Type == RenderLocalLightType::Rect) {
        Gpu.RadianceAndType.w = LocalLightRect;
        Gpu.CookieRightAndTexture = MakeCookieRightAndTexture(Light, Direction);
        Gpu.RectSizeAndSource = core::Vec4{Light.RectHalfSizeM, Light.RectTwoSided ? 2.0f : 1.0f, Light.SourceAreaM2};
    }
    if (Light.Type == RenderLocalLightType::Spot) {
        const f32 CosOuter = std::cos(Light.OuterConeRadians);
        const f32 CosInner = std::cos(Light.InnerConeRadians);
        Gpu.RadianceAndType.w = LocalLightSpot;
        Gpu.DirectionAndCosOuter.w = CosOuter;
        Gpu.SpotParams.x = CosInner;
        Gpu.SpotParams.y = 1.0f / std::max(CosInner - CosOuter, 1.0e-4f);
        Gpu.CookieRightAndTexture = MakeCookieRightAndTexture(Light, Direction);
        Gpu.IesProfile.x = ResolveTextureSlot(Light.IesProfilePath);
        Sphere = ComputeSpotBoundingSphere(Position, Direction, Range, Light.OuterConeRadians);
        if (Light.ToonKeyLight && LightClusters.LastToonKeyLightIndex == NoToonKeyLight) {
            LightClusters.LastToonKeyLightIndex = static_cast<u32>(LightClusters.CpuLocalLights.size());
        }
    }
    Sphere.ViewCenter = core::Vec3(View * core::Vec4{Sphere.ViewCenter, 1.0f});
    LightClusters.CpuLocalLights.push_back(Gpu);
    LightClusters.CpuLightSpheres.push_back(Sphere);
}

bool Renderer::ImplState::PlaceLocalLights(const CameraData& Camera) {
    LightClusters.LastToonKeyLightIndex = NoToonKeyLight;
    LightClusters.CpuLocalLights.clear();
    LightClusters.CpuLightSpheres.clear();
    const bool AnyRect =
        std::ranges::contains(ActiveScene.LocalLights, RenderLocalLightType::Rect, &RenderLocalLight::Type);
    if (AnyRect && !EnsureAreaLightTable()) {
        return false;
    }
    const core::Mat4 View = Camera.ComputeCameraRelativeView();
    for (const RenderLocalLight& Light : ActiveScene.LocalLights) {
        AppendLocalLight(Light, Camera, View);
    }
    return PrepareLocalShadows(Camera);
}

bool Renderer::ImplState::PrepareLocalLights(const CameraData& Camera, u32 RingSlot, GpuSceneGlobals& Globals) {
    VolumetricFog.CpuFogParams.BeamCount = 0;
    const LightClusterResult& Clusters = LightClusters.ClusterResult;
    const LightClusterGrid& Grid = LightClusters.ClusterGrid;
    BuildLightClusters(Grid, ClusterViewOf(Camera), LightClusters.CpuLightSpheres, LightClusters.ClusterResult);
    LightClusters.LastClusterStats = Clusters.Stats;
    Globals.ClusterTilesX = Grid.TilesX;
    Globals.ClusterTilesY = Grid.TilesY;
    Globals.ClusterSlices = Grid.Slices;
    Globals.ClusterZParams = core::Vec4{Clusters.ZScale, Clusters.ZBias, 0.0f, 0.0f};
    if (LightClusters.CpuLocalLights.empty()) {
        return EnsureCasterMap(Shadows.LocalCasterCharacterMap, 0u);
    }
    if (!UploadLocalShadows(RingSlot, Globals)) {
        return false;
    }
    MarkBeamLights(Camera);
    if (!LightClusters.LocalLightRing
             .Upload(RhiDevice, RingSlot, std::as_bytes(std::span(LightClusters.CpuLocalLights))) ||
        !LightClusters.Clusters.Upload(RhiDevice, RingSlot, Clusters)) {
        return false;
    }
    Globals.AreaLightTableBindless = LookTextures.AreaLightTable.BindlessIndex;
    Globals.FirstLightWithSource = FindFirstLocalLight(ActiveScene.LocalLights, LocalLightKind::PointOrSpotWithSource);
    Globals.FirstRectLight = FindFirstLocalLight(ActiveScene.LocalLights, LocalLightKind::Rect);
    Globals.LocalLightBufferBindless = LightClusters.LocalLightRing.GetBindlessIndex(RingSlot);
    Globals.ClusterGridBindless = LightClusters.Clusters.Grid.GetBindlessIndex(RingSlot);
    Globals.ClusterLightIndexBindless = LightClusters.Clusters.Indices.GetBindlessIndex(RingSlot);
    Globals.LocalLightCount = static_cast<u32>(LightClusters.CpuLocalLights.size());
    Globals.ToonKeyLightIndex = LightClusters.LastToonKeyLightIndex;
    return true;
}

bool Renderer::ImplState::UploadLocalShadows(u32 RingSlot, GpuSceneGlobals& Globals) {
    if (!EnsureCasterMap(
            Shadows.LocalCasterCharacterMap,
            NeedsLocalCasterMap() ? Shadows.LocalShadowAtlasResolution : 0u
        )) {
        return false;
    }
    if (Shadows.LocalShadowViews.empty()) {
        return true;
    }
    if (!Shadows.LocalShadowRing.Upload(RhiDevice, RingSlot, std::as_bytes(std::span(Shadows.CpuLocalShadows)))) {
        return false;
    }
    Globals.LocalShadowBufferBindless = Shadows.LocalShadowRing.GetBindlessIndex(RingSlot);
    Globals.LocalShadowAtlasBindless = Shadows.LocalShadowAtlas.GetIndexForGpuTable();
    Globals.LocalCasterMapBindless = Shadows.LocalCasterCharacterMap.Texture.GetIndexForGpuTable();
    Globals.LocalShadowCount = static_cast<u32>(Shadows.LocalShadowViews.size());
    Globals.LocalShadowAtlasTexel = 1.0f / static_cast<f32>(Shadows.LocalShadowAtlasResolution);
    return true;
}

}  // namespace plana::render
