#include "RendererState.h"

namespace plana::render {

namespace {

[[nodiscard]] bool IsShadowCaster(const GpuInstanceData& Instance) {
    return Instance.IndexCount > 0u && (Instance.Flags & interop::InstanceFlagCastShadow) != 0u &&
        (Instance.Flags & interop::InstanceFlagAlphaBlend) == 0u;
}

[[nodiscard]] const KeptShadowTile* FindKeptTile(std::span<const KeptShadowTile> Kept, const LocalShadowView& View) {
    const auto Found = std::ranges::find_if(Kept, [&](const KeptShadowTile& Tile) {
        return Tile.X == View.X && Tile.Y == View.Y && Tile.Size == View.Size;
    });
    return Found == Kept.end() ? nullptr : &*Found;
}

}  // namespace

void Renderer::ImplState::MarkStillCasters(FrameState& F) {
    if (!F.HasLocalShadows) {
        return;
    }
    F.ShadowCasterKeys.resize(F.CpuInstances.size());
    F.ShadowCasters.reserve(F.CpuInstances.size());
    Shadows.StillCasters.BeginFrame(F.CpuInstances.size());
    for (usize Index = 0; Index < F.CpuInstances.size(); ++Index) {
        GpuInstanceData& Instance = F.CpuInstances[Index];
        if (!IsShadowCaster(Instance)) {
            continue;
        }
        const u64 Key = F.ShadowCasterKeys[Index];
        const bool IsStill = Key != 0u && Shadows.StillCasters.ObserveIsStill(Key);
        if (IsStill) {
            Instance.Flags |= interop::InstanceFlagStillCaster;
        }
        F.ShadowCasters.push_back(
            ShadowCaster{
                .BoundingSphere = Instance.BoundingSphere,
                .StillKey = IsStill ? Key : 0u,
                .IsParticle = (Instance.Flags & interop::InstanceFlagParticle) != 0u,
            }
        );
    }
}

void Renderer::ImplState::PlanLocalShadowDraws(FrameState& F) {
    PLANA_PROFILE_SCOPE("Renderer::PlanLocalShadowDraws");
    const std::vector<KeptShadowTile> Kept = std::exchange(Shadows.KeptLocalTiles, {});
    std::vector<ShadowCaster> CastersInRange;
    std::optional<u32> GatheredLight;
    for (LocalShadowView& View : Shadows.LocalShadowViews) {
        if (GatheredLight != View.LightIndex) {
            GatheredLight = View.LightIndex;
            CastersInRange.clear();
            const core::Vec4& Light = LightClusters.CpuLocalLights[View.LightIndex].PositionAndRange;
            std::ranges::copy_if(F.ShadowCasters, std::back_inserter(CastersInRange), [&](const ShadowCaster& Caster) {
                const f32 Reach = Light.w + Caster.BoundingSphere.w;
                const core::Vec3 Offset = core::Vec3{Caster.BoundingSphere} - core::Vec3{Light};
                return Caster.IsParticle || glm::dot(Offset, Offset) <= Reach * Reach;
            });
        }

        const std::array<core::Vec4, 6> Planes = ExtractFrustumPlanesZo(View.ViewProj);
        u64 StillCasterSum = 0;
        bool HasMovingCasters = false;
        for (const ShadowCaster& Caster : CastersInRange) {
            if (Caster.IsParticle || IsSphereInCpuFrustum(Planes, Caster.BoundingSphere)) {
                // A sum, because the order of the casters does not matter.
                StillCasterSum += Caster.StillKey;
                HasMovingCasters |= Caster.StillKey == 0u;
            }
        }

        const core::WorldPosition64& LightPosition = ActiveScene.LocalLights[View.LightIndex].WorldPosition;
        ShadowContentKey Key;
        Key.Add(LightPosition.X).Add(LightPosition.Y).Add(LightPosition.Z).Add(View.LightRelativeViewProj);
        Key.Add(StillCasterSum);
        Key.Add(AssetCache.GetGeometryRevision());
        Key.Add(u64{Shadows.LocalStillCasterMap.Resolution});
        const KeptShadowTile* KeptTile = FindKeptTile(Kept, View);
        View.DrawsStillLayer = KeptTile == nullptr || KeptTile->StillKey != Key.GetValue();
        View.DrawsAtlas = View.DrawsStillLayer || HasMovingCasters || KeptTile->AtlasHasMovingCasters;
        F.KeptLocalTiles.push_back(
            KeptShadowTile{
                .X = View.X,
                .Y = View.Y,
                .Size = View.Size,
                .StillKey = Key.GetValue(),
                .AtlasHasMovingCasters = HasMovingCasters,
            }
        );
    }
}

void Renderer::ImplState::DrawLocalShadowTile(
    rhi::CommandList& PassCommand,
    const FrameState& F,
    const LocalShadowView& View,
    const LocalShadowTilePush& TilePush,
    u32 Slot
) {
    const bool HasCasterMap = Shadows.LocalCasterMap.Texture.IsValid();
    const rhi::GraphicsPipelineHandle FillPipeline =
        HasCasterMap ? Pipelines.ShadowTileFillWithCasterPipeline : Pipelines.ShadowTileFillPipeline;
    const rhi::GraphicsPipelineHandle DrawPipeline =
        HasCasterMap ? Pipelines.LocalShadowWithCasterPipeline : Pipelines.LocalShadowPipeline;
    PassCommand.SetSceneViewportRect(static_cast<i32>(View.X), static_cast<i32>(View.Y), View.Size, View.Size);
    PassCommand.BindGraphicsPipeline(FillPipeline);
    PassCommand.PushConstants(FillPipeline, &TilePush.Fill, sizeof(TilePush.Fill), 0);
    PassCommand.Draw(3, 1, 0, 0);
    ++LastStats.DrawCalls;
    if (F.PbrInstanceCount == 0u) {
        return;
    }

    PassCommand.BindGraphicsPipeline(DrawPipeline);
    PassCommand.BindVertexBuffer(AssetCache.GetVertexBuffer().GetHandle());
    PassCommand.BindIndexBufferU32(AssetCache.GetIndexBuffer().GetHandle());
    ShadowPushConstants Push = TilePush.Geometry;
    Push.LightViewProj = View.ViewProj;
    PassCommand.PushConstants(DrawPipeline, &Push, sizeof(Push), 0);
    PassCommand.DrawIndexedIndirectCount(
        FrameBuffers.IndirectBuffers[F.RingSlot].GetHandle(),
        static_cast<u64>(Slot) * F.IndirectSliceCapacity * sizeof(rhi::DrawIndexedIndirectCommand),
        FrameBuffers.DrawCountBuffers[F.RingSlot].GetHandle(),
        Slot * sizeof(u32),
        F.PbrInstanceCount
    );
    ++LastStats.DrawCalls;
    LastStats.IndirectDrawMaxCount += F.PbrInstanceCount;
}

void Renderer::ImplState::AddLocalShadowPasses(FrameState& F) {
    const std::vector<LocalShadowView>& Views = F.FrameLocalShadowViews;
    if (Views.empty()) {
        return;
    }
    F.LocalShadowAtlas = &Shadows.LocalShadowAtlas;
    LastStats.LocalShadowTiles = static_cast<u32>(Views.size());
    LastStats.LocalShadowTilesDrawn = static_cast<u32>(std::ranges::count_if(Views, &LocalShadowView::DrawsAtlas));
    LastStats.LocalShadowStillTilesDrawn =
        static_cast<u32>(std::ranges::count_if(Views, &LocalShadowView::DrawsStillLayer));

    if (LastStats.LocalShadowStillTilesDrawn > 0u) {
        Graph.AddPass(
            "LocalShadowStillPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteOverDepth(Shadows.LocalStillAtlas);
                if (Shadows.LocalStillCasterMap.Texture.IsValid()) {
                    Builder.WriteOverColor(Shadows.LocalStillCasterMap.Texture);
                }
                ReadIndirectDraws(F, Builder);
                return LocalShadowTilePush{.Geometry = ReadShadowGeometry(F, Builder)};
            },
            [this, &F](rhi::CommandList& PassCommand, const LocalShadowTilePush& TilePush) {
                for (u32 Tile = 0; Tile < static_cast<u32>(F.FrameLocalShadowViews.size()); ++Tile) {
                    const LocalShadowView& View = F.FrameLocalShadowViews[Tile];
                    if (View.DrawsStillLayer) {
                        const u32 Slot = interop::IndirectViewLocalShadowStill0 + Tile;
                        DrawLocalShadowTile(PassCommand, F, View, TilePush, Slot);
                    }
                }
            }
        );
    }
    if (LastStats.LocalShadowTilesDrawn > 0u) {
        Graph.AddPass(
            "LocalShadowAtlasPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteOverDepth(Shadows.LocalShadowAtlas);
                ShadowTileFillPushConstants Fill{};
                Fill.LayerDepthBindless = Builder.ReadTexture(Shadows.LocalStillAtlas);
                if (Shadows.LocalCasterMap.Texture.IsValid()) {
                    Builder.WriteOverColor(Shadows.LocalCasterMap.Texture);
                    Fill.LayerCasterBindless = Builder.ReadTexture(Shadows.LocalStillCasterMap.Texture);
                }
                ReadIndirectDraws(F, Builder);
                return LocalShadowTilePush{.Geometry = ReadShadowGeometry(F, Builder), .Fill = Fill};
            },
            [this, &F](rhi::CommandList& PassCommand, const LocalShadowTilePush& TilePush) {
                for (u32 Tile = 0; Tile < static_cast<u32>(F.FrameLocalShadowViews.size()); ++Tile) {
                    const LocalShadowView& View = F.FrameLocalShadowViews[Tile];
                    if (View.DrawsAtlas) {
                        DrawLocalShadowTile(PassCommand, F, View, TilePush, interop::IndirectViewLocalShadow0 + Tile);
                    }
                }
            }
        );
    }
}

}  // namespace plana::render
