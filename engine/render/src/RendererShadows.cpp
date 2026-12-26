#include "RendererState.h"

namespace plana::render {

bool Renderer::ImplState::EnsureLocalShadowAtlas(u32 Resolution) {
    if (Shadows.LocalShadowAtlas.IsValid() && Shadows.LocalShadowAtlasResolution == Resolution) {
        return true;
    }
    PLANA_PROFILE_SCOPE("Renderer::EnsureLocalShadowAtlas");
    const bool Created = Shadows.LocalShadowAtlas.Create(
        RhiDevice,
        rhi::TextureDescription{
            .Width = Resolution,
            .Height = Resolution,
            .MipLevels = 1,
            .ArrayLayers = 1,
            .Dimension = rhi::TextureDimension::Texture2DArray,
            .PixelFormat = rhi::Format::D32Float,
            .Usage = rhi::TextureUsage::DepthStencilAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "LocalShadowAtlas",
        },
        ShadowCompareSampler
    );
    Shadows.LocalShadowAtlasResolution = Created ? Resolution : 0u;
    return Created;
}

bool Renderer::ImplState::PrepareLocalShadows(const CameraData& Camera) {
    Probes.CpuLocalLights.clear();
    Shadows.LocalShadowViews.clear();
    Shadows.CpuLocalShadows.clear();
    Shadows.ShadowCandidates.clear();
    const RenderLocalLightSettings& Settings = ActiveScene.LocalLightSettings;
    if (Settings.MaxShadowedLights == 0u) {
        return true;
    }
    const std::vector<RenderLocalLight>& Lights = ActiveScene.LocalLights;
    for (u32 Index = 0; Index < static_cast<u32>(Lights.size()); ++Index) {
        const RenderLocalLight& Light = Lights[Index];
        if (!Light.CastShadows || !IsLightSphereInFrustum(Index, Camera)) {
            continue;
        }
        const core::Vec3 Position = core::Vec3(LightClusters.CpuLocalLights[Index].PositionAndRange);
        const f32 Distance = std::max(glm::length(Position), 0.5f);
        Shadows.ShadowCandidates.push_back(
            LocalShadowCandidate{
                .LightIndex = Index,
                .Priority = std::max(Light.RangeM, 0.01f) / Distance,
                .IsPoint = Light.Type != RenderLocalLightType::Spot,
            }
        );
    }
    AllocateLocalShadowTiles(
        Shadows.ShadowCandidates,
        Settings.MaxShadowedLights,
        interop::LocalShadowViewCount,
        Settings.ShadowAtlasResolution,
        Shadows.ShadowTiles
    );
    const usize CameraTiles = Shadows.ShadowTiles.size();
    PlaceShadowViews(Shadows.ShadowTiles, LightClusters.CpuLocalLights);
    AppendProbeShadowTiles(Camera);
    PlaceShadowViews(std::span(Shadows.ShadowTiles).subspan(CameraTiles), Probes.CpuLocalLights);
    return Shadows.ShadowTiles.empty() || EnsureLocalShadowAtlas(Settings.ShadowAtlasResolution);
}

// The lamps around the probe that is captured in this frame get the tiles that the camera leaves free, or the light of
// those that the camera does not see would pass through the walls into the capture.
void Renderer::ImplState::AppendProbeShadowTiles(const CameraData& Camera) {
    const RenderReflectionProbe* const Probe = FindProbeToCapture();
    if (Probe == nullptr) {
        return;
    }
    Probes.CpuLocalLights = LightClusters.CpuLocalLights;
    Shadows.ShadowCandidates.clear();
    const core::Vec3 Center = Probe->WorldPosition.ToCameraRelative(Camera.WorldOrigin);
    for (u32 Index = 0; Index < static_cast<u32>(ActiveScene.LocalLights.size()); ++Index) {
        const RenderLocalLight& Light = ActiveScene.LocalLights[Index];
        if (!Light.CastShadows || std::ranges::contains(Shadows.ShadowTiles, Index, &LocalShadowTile::LightIndex)) {
            continue;
        }
        const core::Vec4& PositionAndRange = LightClusters.CpuLocalLights[Index].PositionAndRange;
        const core::Vec3 FromProbe = glm::abs(core::Vec3(PositionAndRange) - Center);
        const f32 DistanceToRoom = glm::length(glm::max(FromProbe - Probe->HalfExtentsM, core::Vec3{0.0f}));
        if (DistanceToRoom >= PositionAndRange.w) {
            continue;
        }
        // Never above zero, so that they take the smallest tiles, the nearest lamps first.
        Shadows.ShadowCandidates.push_back(
            LocalShadowCandidate{
                .LightIndex = Index,
                .Priority = -glm::length(FromProbe) / PositionAndRange.w,
                .IsPoint = Light.Type != RenderLocalLightType::Spot,
            }
        );
    }
    AppendLocalShadowTiles(
        Shadows.ShadowCandidates,
        ActiveScene.LocalLightSettings.MaxShadowedLights,
        interop::LocalShadowViewCount,
        ActiveScene.LocalLightSettings.ShadowAtlasResolution,
        Shadows.ShadowTiles
    );
}

void Renderer::ImplState::PlaceShadowViews(
    std::span<const LocalShadowTile> Tiles,
    std::vector<GpuLocalLight>& GpuLights
) {
    const std::vector<RenderLocalLight>& Lights = ActiveScene.LocalLights;
    const f32 AtlasF = static_cast<f32>(ActiveScene.LocalLightSettings.ShadowAtlasResolution);
    for (const LocalShadowTile& Tile : Tiles) {
        GpuLocalLight& Gpu = GpuLights[Tile.LightIndex];
        const core::Mat4 ViewProj = BuildLocalShadowViewProj(Lights[Tile.LightIndex], Gpu, Tile);
        if (Tile.Face == 0u) {
            Gpu.SpotParams.w = static_cast<f32>(Shadows.LocalShadowViews.size());
        }
        Shadows.CpuLocalShadows.push_back(
            GpuLocalShadow{
                .CameraRelativeViewProj = ViewProj,
                .AtlasRect = core::Vec4{
                    static_cast<f32>(Tile.X) / AtlasF,
                    static_cast<f32>(Tile.Y) / AtlasF,
                    static_cast<f32>(Tile.Size) / AtlasF,
                    static_cast<f32>(Tile.Size) / AtlasF,
                },
            }
        );
        Shadows.LocalShadowViews.push_back(
            LocalShadowView{
                .ViewProj = ViewProj,
                .Planes = ExtractFrustumPlanesZo(ViewProj),
                .X = Tile.X,
                .Y = Tile.Y,
                .Size = Tile.Size,
                .SkipLightSources = Lights[Tile.LightIndex].SourceAreaM2 > 0.0f,
            }
        );
    }
}

core::Mat4 Renderer::ImplState::BuildLocalShadowViewProj(
    const RenderLocalLight& Light,
    const GpuLocalLight& Gpu,
    const LocalShadowTile& Tile
) {
    const core::Vec3 Position = core::Vec3(Gpu.PositionAndRange);
    const f32 Range = Gpu.PositionAndRange.w;
    const f32 NearPlane = std::max(0.05f, Range * 0.002f);
    if (Light.Type != RenderLocalLightType::Spot) {
        static_assert(LocalShadowPointFaceCount == ReflectionProbeFaceCount, "both are the six cube map faces");
        const f32 TangentHalfFov = 1.0f + (2.0f * PointShadowGuardTexels / static_cast<f32>(std::max(Tile.Size, 8u)));
        return glm::perspectiveRH_ZO(2.0f * std::atan(TangentHalfFov), 1.0f, NearPlane, Range) *
            BuildCubeFaceView(Tile.Face, Position);
    }
    const core::Vec3 Direction = core::Vec3(Gpu.DirectionAndCosOuter);
    const core::Vec3 Up = (std::abs(Direction.y) > 0.99f) ? -core::Axis::Forward : core::Axis::Up;
    const f32 FovY = std::min((Light.OuterConeRadians * 2.0f) + glm::radians(2.0f), glm::radians(176.0f));
    return glm::perspectiveRH_ZO(FovY, 1.0f, NearPlane, Range) * glm::lookAtRH(Position, Position + Direction, Up);
}

bool Renderer::ImplState::EnsureShadowMapArray(u32 DesiredResolution) {
    const u32 ClampedResolution = std::clamp(DesiredResolution, 256u, 4096u);
    if (Shadows.ShadowArray.IsValid() && Shadows.ShadowMapResolution == ClampedResolution) {
        return true;
    }
    PLANA_PROFILE_SCOPE("Renderer::EnsureShadowMapArray::Recreate");

    const bool Created = Shadows.ShadowArray.Create(
        RhiDevice,
        rhi::TextureDescription{
            .Width = ClampedResolution,
            .Height = ClampedResolution,
            .MipLevels = 1,
            .ArrayLayers = MaxShadowCascades,
            .Dimension = rhi::TextureDimension::Texture2DArray,
            .PixelFormat = rhi::Format::D32Float,
            .Usage = rhi::TextureUsage::DepthStencilAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "CsmShadowDepthArray",
        },
        ShadowCompareSampler
    );
    if (Created) {
        Shadows.ShadowMapResolution = ClampedResolution;
    }
    return Created;
}

bool Renderer::ImplState::EnsureCasterMap(CasterCharacterMap& Map, u32 Resolution) {
    if (Map.Resolution == Resolution) {
        return true;
    }
    Map.Texture.Destroy(RhiDevice);
    Map.Resolution = 0u;
    if (Resolution == 0u) {
        return true;
    }
    const bool Created = Map.Texture.Create(
        RhiDevice,
        rhi::TextureDescription{
            .Width = Resolution,
            .Height = Resolution,
            .MipLevels = 1,
            .PixelFormat = CasterMapFormat,
            .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "ShadowCasterMap",
        },
        LinearClampSampler
    );
    if (Created) {
        Map.Resolution = Resolution;
    }
    return Created;
}

bool Renderer::ImplState::NeedsLocalCasterMap() const {
    return Shadows.CascadeCasterMaps[0].Texture.IsValid() && !Shadows.LocalShadowViews.empty() &&
        LightClusters.LastToonKeyLightIndex < LightClusters.CpuLocalLights.size();
}

// Most casters are solid and only leave their depth. They come first, so a character writes its id into the caster map
// only where nothing solid is nearer to the light.
void Renderer::ImplState::AddShadowPasses(FrameState& F) {
    for (u32 Cascade = 0; Cascade < F.ActiveCascadeCount; ++Cascade) {
        GraphTexture& CasterCharacterMap = Shadows.CascadeCasterMaps[Cascade].Texture;
        const rhi::GraphicsPipelineHandle DepthOnly = CasterCharacterMap.IsValid()
            ? Pipelines.CsmShadowWithCasterDepthOnlyPipeline
            : Pipelines.CsmShadowDepthOnlyPipeline;
        const rhi::GraphicsPipelineHandle Shaded =
            CasterCharacterMap.IsValid() ? Pipelines.CsmShadowWithCasterPipeline : Pipelines.CsmShadowPipeline;
        Graph.AddPass(
            "CsmShadowPass_" + std::to_string(Cascade),
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteClearedDepthSubresource(Shadows.ShadowArray, 0, Cascade);
                if (CasterCharacterMap.IsValid()) {
                    Builder.WriteClearedColor(CasterCharacterMap, core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});
                }
                ReadIndirectDraws(F, Builder);
                ShadowPushConstants Push = ReadShadowGeometry(F, Builder);
                Push.LightViewProj = F.CascadeMatrices[Cascade];
                return Push;
            },
            [this, &F, DepthOnly, Shaded, Cascade](rhi::CommandList& PassCommand, const ShadowPushConstants& Push) {
                PassCommand.SetSceneViewport(Shadows.ShadowMapResolution, Shadows.ShadowMapResolution);
                DrawIndirectBucket(PassCommand, F, DepthOnly, Push, interop::IndirectBucketShadowCascade0 + Cascade);
                DrawIndirectBucket(PassCommand, F, Shaded, Push, interop::IndirectBucketFragmentCascade0 + Cascade);
            }
        );
    }

    if (Shadows.LocalShadowViews.empty()) {
        return;
    }
    F.LocalShadowAtlas = &Shadows.LocalShadowAtlas;
    LastStats.LocalShadowTiles = static_cast<u32>(Shadows.LocalShadowViews.size());
    GraphTexture& CasterCharacterMap = Shadows.LocalCasterCharacterMap.Texture;
    const rhi::GraphicsPipelineHandle DepthOnly = CasterCharacterMap.IsValid()
        ? Pipelines.LocalShadowWithCasterDepthOnlyPipeline
        : Pipelines.LocalShadowDepthOnlyPipeline;
    const rhi::GraphicsPipelineHandle Shaded =
        CasterCharacterMap.IsValid() ? Pipelines.LocalShadowWithCasterPipeline : Pipelines.LocalShadowPipeline;
    Graph.AddPass(
        "LocalShadowAtlasPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteClearedDepthSubresource(Shadows.LocalShadowAtlas, 0, 0);
            if (CasterCharacterMap.IsValid()) {
                Builder.WriteClearedColor(CasterCharacterMap, core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});
            }
            ReadIndirectDraws(F, Builder);
            return ReadShadowGeometry(F, Builder);
        },
        [this, &F, DepthOnly, Shaded](rhi::CommandList& PassCommand, ShadowPushConstants Push) {
            const auto DrawTiles = [&](rhi::GraphicsPipelineHandle Pipeline, u32 FirstView) {
                for (u32 Tile = 0; Tile < Shadows.LocalShadowViews.size(); ++Tile) {
                    const LocalShadowView& View = Shadows.LocalShadowViews[Tile];
                    PassCommand
                        .SetSceneViewportRect(static_cast<i32>(View.X), static_cast<i32>(View.Y), View.Size, View.Size);
                    Push.LightViewProj = View.ViewProj;
                    DrawIndirectBucket(PassCommand, F, Pipeline, Push, FirstView + Tile);
                }
            };
            DrawTiles(DepthOnly, interop::IndirectBucketLocalShadow0);
            DrawTiles(Shaded, interop::IndirectBucketFragmentLocalShadow0);
        }
    );
}

}  // namespace plana::render
