#include <algorithm>
#include <cmath>

#include "RendererState.h"
#include "plana/render/DecalPlan.h"

namespace plana::render {

namespace {

core::Vec4 ScaledAxis(const core::Vec3& Axis, f32 HalfExtent) {
    return core::Vec4{Axis / std::max(HalfExtent, 1.0e-4f), 0.0f};
}

}  // namespace

void Renderer::ImplState::UpdateRiverBanks() {
    std::erase_if(Decals.Banks, [this](DecalState::BanksTexture& Old) {
        const bool Unused =
            std::ranges::find(ActiveScene.Decals, Old.Banks, &RenderDecal::Banks) == ActiveScene.Decals.end();
        if (Unused) {
            DestroySampledTexture(RhiDevice, Old.WetHeights);
        }
        return Unused;
    });
    for (const RenderDecal& Decal : ActiveScene.Decals) {
        if (Decal.Banks == nullptr ||
            std::ranges::find(Decals.Banks, Decal.Banks, &DecalState::BanksTexture::Banks) != Decals.Banks.end()) {
            continue;
        }
        const core::Result<SampledTexture> Created = CreateSampledTexture2D(
            RhiDevice,
            LinearClampSampler,
            Decal.Banks->CellCount,
            rhi::Format::R32Float,
            std::as_bytes(std::span(Decal.Banks->WetHeights)),
            "RiverBanks"
        );
        SampledTexture WetHeights{};
        if (Created) {
            WetHeights = *Created;
        } else {
            PLANA_LOG_ERROR("The banks of a river stay dry: {}", Created.error().Message);
        }
        Decals.Banks.push_back({.Banks = Decal.Banks, .WetHeights = WetHeights});
    }
}

bool Renderer::ImplState::PrepareDecals(const CameraData& Camera, u32 RingSlot, GpuSceneGlobals& Globals) {
    const std::vector<RenderDecal>& SceneDecals = ActiveScene.Decals;
    Decals.CpuDecals.clear();
    Decals.CpuBoxes.clear();
    Globals.DecalCount = 0;
    UpdateRiverBanks();
    if (SceneDecals.empty()) {
        return true;
    }
    const core::Mat4 View = Camera.ComputeCameraRelativeView();
    const core::Mat3 ViewRotation(View);
    const std::vector<u32> Order =
        PlanDecalDrawOrder(SceneDecals, Camera.WorldOrigin, ActiveScene.DecalSettings.MaxDecals);
    for (const u32 Index : Order) {
        const RenderDecal& Decal = SceneDecals[Index];
        const core::Vec3 Center = Decal.WorldPosition.ToCameraRelative(Camera.WorldOrigin);
        core::Vec4 Right = ScaledAxis(Decal.Right, Decal.HalfExtentsM.x);
        Right.w = ResolveTextureSlot(Decal.BaseColorTexturePath);
        core::Vec4 Up = ScaledAxis(Decal.Up, Decal.HalfExtentsM.y);
        if (Decal.Banks != nullptr) {
            const auto Found = std::ranges::find(Decals.Banks, Decal.Banks, &DecalState::BanksTexture::Banks);
            if (Found == Decals.Banks.end() || !Found->WetHeights.IsValid()) {
                continue;
            }
            Up.w = static_cast<f32>(Found->WetHeights.BindlessIndex + 1u);
        }
        Decals.CpuDecals.push_back(
            GpuDecal{
                .RightAndTexture = Right,
                .UpAndBanks = Up,
                .Forward = ScaledAxis(Decal.Forward, Decal.HalfExtentsM.z),
                .CenterAndWetness = core::Vec4{Center, Decal.WetnessRatio},
                .ColorAndOpacity = core::Vec4{Decal.Color, Decal.Opacity},
                .Params = core::Vec4{Decal.Roughness, Decal.RoughnessBlend, Decal.CosFadeStart, Decal.CosFadeEnd},
            }
        );
        Decals.CpuBoxes.push_back(
            LightClusterBox{
                .ViewCenter = core::Vec3(View * core::Vec4{Center, 1.0f}),
                .ViewHalfAxes = {
                    ViewRotation * (Decal.Right * Decal.HalfExtentsM.x),
                    ViewRotation * (Decal.Up * Decal.HalfExtentsM.y),
                    ViewRotation * (Decal.Forward * Decal.HalfExtentsM.z),
                },
            }
        );
    }

    BuildBoxClusters(LightClusters.ClusterGrid, ClusterViewOf(Camera), Decals.CpuBoxes, Decals.ClusterScratch);
    if (!Decals.DecalRing.Upload(RhiDevice, RingSlot, std::as_bytes(std::span(Decals.CpuDecals))) ||
        !Decals.Clusters.Upload(RhiDevice, RingSlot, Decals.ClusterScratch)) {
        return false;
    }
    Globals.DecalBufferBindless = Decals.DecalRing.GetBindlessIndex(RingSlot);
    Globals.DecalClusterGridBindless = Decals.Clusters.Grid.GetBindlessIndex(RingSlot);
    Globals.DecalClusterIndexBindless = Decals.Clusters.Indices.GetBindlessIndex(RingSlot);
    Globals.DecalCount = static_cast<u32>(Decals.CpuDecals.size());
    return true;
}

}  // namespace plana::render
