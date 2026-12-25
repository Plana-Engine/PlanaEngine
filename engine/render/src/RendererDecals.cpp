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

bool Renderer::ImplState::PrepareDecals(const CameraData& Camera, u32 RingSlot, GpuSceneGlobals& Globals) {
    const std::vector<RenderDecal>& SceneDecals = ActiveScene.Decals;
    Decals.CpuDecals.clear();
    Decals.CpuBoxes.clear();
    Globals.DecalCount = 0;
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
        Decals.CpuDecals.push_back(
            GpuDecal{
                .RightAndTexture = Right,
                .Up = ScaledAxis(Decal.Up, Decal.HalfExtentsM.y),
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
