#include <algorithm>
#include <cmath>

#include "RendererState.h"
#include "plana/render/DecalPlan.h"

namespace plana::render {

namespace {

// A unit axis divided by the box's half size along it (dot(P - Center, axis) is in [-1, 1] inside the box).
core::Vec4 ScaledAxis(const core::Vec3& Axis, f32 HalfExtent) {
    return core::Vec4{Axis / std::max(HalfExtent, 1.0e-4f), 0.0f};
}

}  // namespace

bool Renderer::ImplState::PrepareDecals(const CameraData& Camera, u32 RingSlot, GpuSceneGlobals& Globals) {
    const std::vector<RenderDecal>& SceneDecals = ActiveScene.Decals;
    Decals.CpuDecals.clear();
    Decals.CpuSpheres.clear();
    Globals.DecalCount = 0;
    if (SceneDecals.empty()) {
        return true;
    }
    const core::Mat4 View = Camera.ComputeCameraRelativeView();
    const std::vector<u32> Order =
        PlanDecalDrawOrder(SceneDecals, Camera.WorldOrigin, ActiveScene.DecalSettings.MaxDecals);
    for (const u32 Index : Order) {
        const RenderDecal& Decal = SceneDecals[Index];
        const core::Vec3 Center = Decal.WorldPosition.ToCameraRelative(Camera.WorldOrigin);
        u32 Texture = rhi::Device::InvalidBindlessIndex;
        if (!Decal.BaseColorTexturePath.empty() && Assets != nullptr) {
            Texture = AssetCache.ResolveTexture(*Assets, Decal.BaseColorTexturePath, true);
        }
        // Index + 1 as a float (exact below 2^24 slots), so 0 means no texture.
        const f32 TextureSlot = Texture == rhi::Device::InvalidBindlessIndex ? 0.0f : static_cast<f32>(Texture + 1u);
        core::Vec4 Right = ScaledAxis(Decal.Right, Decal.HalfExtentsM.x);
        Right.w = TextureSlot;
        Decals.CpuDecals.push_back(
            GpuDecal{
                .RightAndTexture = Right,
                .Up = ScaledAxis(Decal.Up, Decal.HalfExtentsM.y),
                .Forward = ScaledAxis(Decal.Forward, Decal.HalfExtentsM.z),
                .Center = core::Vec4{Center, 0.0f},
                .ColorAndOpacity = core::Vec4{Decal.Color, Decal.Opacity},
                .Params = core::Vec4{Decal.Roughness, Decal.RoughnessBlend, Decal.CosFadeStart, Decal.CosFadeEnd},
            }
        );
        Decals.CpuSpheres.push_back(
            LightClusterSphere{
                .ViewCenter = core::Vec3(View * core::Vec4{Center, 1.0f}),
                .Radius = glm::length(Decal.HalfExtentsM),
            }
        );
    }

    const LightClusterView ClusterView{
        .HalfFovSlopeY = std::tan(Camera.FovYRadians * 0.5f),
        .AspectRatio = Camera.AspectRatio,
        .NearPlane = Camera.NearPlane,
        .FarPlane = Camera.FarPlane,
    };
    // Each cluster lists its decals in ascending input order, which is the draw order.
    BuildLightClusters(LightClusters.ClusterGrid, ClusterView, Decals.CpuSpheres, Decals.ClusterScratch);
    const usize DecalBytes = Decals.CpuDecals.size() * sizeof(GpuDecal);
    const usize GridBytes = Decals.ClusterScratch.ClusterOffsetCount.size() * sizeof(u32);
    const usize IndexBytes = std::max<usize>(Decals.ClusterScratch.LightIndices.size(), 1u) * sizeof(u32);
    if (!Decals.DecalRing.Ensure(RhiDevice, DecalBytes, "DecalBuffer") ||
        !Decals.ClusterGridRing.Ensure(RhiDevice, GridBytes, "DecalClusterGrid") ||
        !Decals.ClusterIndexRing.Ensure(RhiDevice, IndexBytes, "DecalClusterIndices")) {
        return false;
    }
    Decals.DecalRing.Upload(RhiDevice, RingSlot, Decals.CpuDecals.data(), DecalBytes);
    Decals.ClusterGridRing.Upload(RhiDevice, RingSlot, Decals.ClusterScratch.ClusterOffsetCount.data(), GridBytes);
    Decals.ClusterIndexRing.Upload(
        RhiDevice,
        RingSlot,
        Decals.ClusterScratch.LightIndices.data(),
        Decals.ClusterScratch.LightIndices.size() * sizeof(u32)
    );
    Globals.DecalBufferBindless = Decals.DecalRing.Bindless[RingSlot];
    Globals.DecalClusterGridBindless = Decals.ClusterGridRing.Bindless[RingSlot];
    Globals.DecalClusterIndexBindless = Decals.ClusterIndexRing.Bindless[RingSlot];
    Globals.DecalCount = static_cast<u32>(Decals.CpuDecals.size());
    return true;
}

}  // namespace plana::render
