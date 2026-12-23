#include <limits>

#include "RendererState.h"

namespace plana::render {

namespace {

constexpr u32 InstanceFlagsNotInRayScene = interop::InstanceFlagAlphaBlend | interop::InstanceFlagParticle;
constexpr u64 UnusedFramesBeforeRelease = 60;

[[nodiscard]] std::array<f32, 12> ToRowMajor3x4(const core::Mat4& Model) {
    const core::Mat4 Rows = glm::transpose(Model);
    std::array<f32, 12> Result{};
    std::memcpy(Result.data(), &Rows[0][0], sizeof(Result));
    return Result;
}

[[nodiscard]] u32 RayMaskOf(u32 InstanceFlags) {
    if ((InstanceFlags & interop::InstanceFlagDeformed) != 0u) {
        return RayMaskMoving;
    }
    return (InstanceFlags & interop::InstanceFlagLightSource) != 0u ? RayMaskLightSource : RayMaskStatic;
}

}  // namespace

bool Renderer::ImplState::EnsureRaySceneTopLevel(u32 InstanceCount) {
    if (RayScene.TopLevel.IsValid() && InstanceCount <= RayScene.TopLevelCapacity) {
        return true;
    }
    if (RayScene.TopLevel.IsValid()) {
        RhiDevice.WaitIdle();
        RhiDevice.DestroyAccelerationStructure(RayScene.TopLevel);
    }
    const u32 Capacity = std::max(InstanceCount * 2u, 256u);
    RayScene.TopLevel = RhiDevice.CreateTopLevelAccelerationStructure(Capacity, "RaySceneTopLevel");
    RayScene.TopLevelCapacity = RayScene.TopLevel.IsValid() ? Capacity : 0u;
    if (!RayScene.TopLevel.IsValid()) {
        return false;
    }
    RhiDevice.SetSceneAccelerationStructure(RayScene.TopLevel);
    return true;
}

rhi::AccelerationStructureHandle Renderer::ImplState::FindOrBuildRayMesh(
    const std::vector<RayMeshSlice>& Slices,
    bool Deformed
) {
    if (const auto Found = RayScene.Meshes.find(Slices); Found != RayScene.Meshes.end()) {
        Found->second.LastUsedFrame = RenderedFrames;
        if (Deformed && Found->second.BottomLevel.IsValid()) {
            RayScene.Builds.push_back({.BottomLevel = Found->second.BottomLevel, .Refit = true});
        }
        return Found->second.BottomLevel;
    }
    const u32 VertexCapacity = AssetCache.GetVertexCapacity();
    rhi::BottomLevelDescription Description{
        .VertexBuffer = AssetCache.GetVertexBuffer().GetHandle(),
        .VertexStrideBytes = sizeof(asset::PbrStaticVertex),
        .IndexBuffer = AssetCache.GetIndexBuffer().GetHandle(),
        .AllowRefit = Deformed,
        .DebugName = "RaySceneMesh",
    };
    for (const RayMeshSlice& Slice : Slices) {
        if (Slice.BaseVertex < 0 || std::cmp_greater_equal(Slice.BaseVertex, VertexCapacity)) {
            return {};
        }
        Description.Geometries.push_back(
            rhi::BottomLevelGeometry{
                .VertexOffsetBytes = static_cast<u64>(Slice.BaseVertex) * sizeof(asset::PbrStaticVertex),
                .VertexCount = VertexCapacity - static_cast<u32>(Slice.BaseVertex),
                .IndexOffsetBytes = static_cast<u64>(Slice.FirstIndex) * sizeof(u32),
                .IndexCount = Slice.IndexCount,
                .Opaque = !Slice.AlphaMask,
            }
        );
    }
    const rhi::AccelerationStructureHandle BottomLevel = RhiDevice.CreateBottomLevelAccelerationStructure(Description);
    RayScene.Meshes.emplace(Slices, RayMesh{.BottomLevel = BottomLevel, .LastUsedFrame = RenderedFrames});
    if (BottomLevel.IsValid()) {
        RayScene.Builds.push_back({.BottomLevel = BottomLevel});
    }
    return BottomLevel;
}

void Renderer::ImplState::ReleaseRayMeshes(u64 LastUsedBefore) {
    std::erase_if(RayScene.Meshes, [&](const auto& Entry) {
        if (Entry.second.LastUsedFrame >= LastUsedBefore) {
            return false;
        }
        RhiDevice.DestroyAccelerationStructure(Entry.second.BottomLevel);
        return true;
    });
}

void Renderer::ImplState::GatherRaySlices(
    const FrameState& F,
    usize First,
    usize Count,
    std::vector<RayMeshSlice>& OutSlices
) const {
    OutSlices.clear();
    for (const GpuInstanceData& Instance : std::span(F.CpuInstances).subspan(First, Count)) {
        OutSlices.push_back(
            RayMeshSlice{
                .FirstIndex = Instance.FirstIndex,
                .IndexCount = Instance.IndexCount,
                .BaseVertex = Instance.BaseVertex,
                .AlphaMask = AssetCache.IsMaterialAlphaMask(Instance.MaterialIndex),
            }
        );
    }
}

// Only the GPU knows where the particles are: the pass that moves them writes the transform of each living one.
void Renderer::ImplState::AppendRayParticles(const FrameState& F, std::vector<RayMeshSlice>& Slices) {
    for (const ParticleMeshInstanceRange& Range : Particles.MeshInstances) {
        if (Range.Particles == 0u) {
            continue;
        }
        GatherRaySlices(F, Range.First, Range.PerParticle, Slices);
        const bool Drawn = Slices.front().IndexCount > 0u;
        const rhi::AccelerationStructureHandle BottomLevel =
            Drawn ? FindOrBuildRayMesh(Slices, false) : rhi::AccelerationStructureHandle{};
        for (u32 Particle = 0; Particle < Range.Particles; ++Particle) {
            RayScene.Instances.push_back(
                rhi::AccelerationStructureInstance{
                    .Transform = rhi::InactiveInstanceTransform,
                    .CustomIndex = Range.First + Particle * Range.PerParticle,
                    // Particles move like characters do, so probe rays pass through them too.
                    .Mask = static_cast<u8>(RayMaskMoving | RayMaskShadowCaster | RayMaskLocalShadowCaster),
                    .BottomLevel = BottomLevel,
                }
            );
        }
    }
}

bool Renderer::ImplState::PrepareRayScene(const FrameState& F) {
    RayScene.Active = false;
    if (!RhiDevice.GetProperties().SupportsRayQuery ||
        (!F.RunScreenReflections && !F.RunSunVisibility && !F.RunPanelVisibility && !WantsProbeGi(F))) {
        return true;
    }
    PLANA_PROFILE_SCOPE("Renderer::PrepareRayScene");

    if (AssetCache.GetGeometryRevision() != RayScene.GeometryRevision ||
        AssetCache.GetVertexBuffer().GetHandle() != RayScene.VertexBuffer) {
        ReleaseRayMeshes(std::numeric_limits<u64>::max());
        RayScene.GeometryRevision = AssetCache.GetGeometryRevision();
        RayScene.VertexBuffer = AssetCache.GetVertexBuffer().GetHandle();
    }
    ReleaseRayMeshes(RenderedFrames - std::min<u64>(RenderedFrames, UnusedFramesBeforeRelease));
    RayScene.Builds.clear();
    RayScene.Instances.clear();
    const auto IsHit = [&](usize Index) {
        const GpuInstanceData& Instance = F.CpuInstances[Index];
        const bool Deformed = (Instance.Flags & interop::InstanceFlagDeformed) != 0u;
        // Only reflection and sun rays hit characters, so probe rays alone need no structure for them.
        return (Instance.Flags & InstanceFlagsNotInRayScene) == 0u && Instance.IndexCount > 0u &&
            (!Deformed || F.RunScreenReflections || F.RunSunVisibility || F.RunPanelVisibility);
    };
    std::vector<RayMeshSlice> Slices;
    AppendRayParticles(F, Slices);
    for (usize First = 0, Next = 0; First < F.CpuInstances.size(); First = Next) {
        Next = First + 1u;
        if (!IsHit(First)) {
            continue;
        }
        const GpuInstanceData& Instance = F.CpuInstances[First];
        const bool Deformed = (Instance.Flags & interop::InstanceFlagDeformed) != 0u;
        const bool CastsShadow = (Instance.Flags & interop::InstanceFlagCastShadow) != 0u;
        // The submeshes of a character move together, so they share one structure: hits add the geometry index.
        while (Deformed && Next < F.CpuInstances.size() && IsHit(Next) &&
               (F.CpuInstances[Next].Flags & interop::InstanceFlagDeformed) != 0u &&
               ((F.CpuInstances[Next].Flags & interop::InstanceFlagCastShadow) != 0u) == CastsShadow &&
               F.CpuInstances[Next].CameraRelativeModel == Instance.CameraRelativeModel) {
            ++Next;
        }
        GatherRaySlices(F, First, Next - First, Slices);
        const rhi::AccelerationStructureHandle BottomLevel = FindOrBuildRayMesh(Slices, Deformed);
        if (!BottomLevel.IsValid()) {
            continue;
        }
        RayScene.Instances.push_back(
            rhi::AccelerationStructureInstance{
                .Transform = ToRowMajor3x4(Instance.CameraRelativeModel),
                .CustomIndex = static_cast<u32>(First),
                .Mask = static_cast<u8>(
                    RayMaskOf(Instance.Flags) | (CastsShadow ? RayMaskShadowCaster : 0u) |
                    (CastsShadow && (Instance.Flags & interop::InstanceFlagLightSource) == 0u ? RayMaskLocalShadowCaster
                                                                                              : 0u)
                ),
                .BottomLevel = BottomLevel,
            }
        );
    }
    if (!EnsureRaySceneTopLevel(static_cast<u32>(RayScene.Instances.size()))) {
        return false;
    }
    RayScene.Active = true;
    return true;
}

void Renderer::ImplState::AddRayScenePass() {
    if (!RayScene.Active) {
        return;
    }
    Graph.AddPass(
        "RayScenePass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadBuffer(AssetCache.GetVertexBuffer());
            Builder.ReadBuffer(AssetCache.GetIndexBuffer());
            Builder.MarkSideEffect();
        },
        [this](rhi::CommandList& PassCommand) {
            PassCommand.BuildBottomLevelAccelerationStructures(RayScene.Builds);
            PassCommand.BuildTopLevelAccelerationStructure(RayScene.TopLevel, RayScene.Instances);
        }
    );
}

}  // namespace plana::render
