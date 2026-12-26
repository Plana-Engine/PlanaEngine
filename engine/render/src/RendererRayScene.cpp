#include <limits>
#include <ranges>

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

[[nodiscard]] bool IsDeformed(const GpuInstanceData& Instance) noexcept {
    return (Instance.Flags & interop::InstanceFlagDeformed) != 0u;
}

// The rays that hit the instance.
[[nodiscard]] u8 RayMaskOf(const GpuInstanceData& Instance) noexcept {
    const bool LightSource = (Instance.Flags & interop::InstanceFlagLightSource) != 0u;
    u32 Mask = LightSource ? RayMaskLightSource : RayMaskStatic;
    if (IsDeformed(Instance)) {
        Mask = RayMaskMoving;
    }
    if ((Instance.Flags & interop::InstanceFlagCastShadow) != 0u) {
        Mask |= RayMaskShadowCaster | (LightSource ? 0u : RayMaskShadowCasterNoLightSource);
    }
    return static_cast<u8>(Mask);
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

rhi::AccelerationStructureHandle Renderer::ImplState::FindOrBuildRayMesh(std::span<const GpuInstanceData> Submeshes) {
    const bool Deformed = IsDeformed(Submeshes.front());
    std::vector<u32> FirstVertices;
    FirstVertices.reserve(Submeshes.size());
    for (const GpuInstanceData& Submesh : Submeshes) {
        if (Submesh.BaseVertex < 0 || std::cmp_greater_equal(Submesh.BaseVertex, AssetCache.GetVertexCapacity())) {
            return {};
        }
        FirstVertices.push_back(static_cast<u32>(Submesh.BaseVertex));
    }
    const std::vector<RayMeshSlice> Slices = MakeRaySlices(Submeshes);
    RayMeshSet& Set = RayScene.Meshes[Slices];
    const usize Place = Deformed ? Set.TakenByCharacters++ : 0u;
    if (Place < Set.Meshes.size()) {
        RayMesh& Found = Set.Meshes[Place];
        Found.LastUsedFrame = RenderedFrames;
        if (Deformed && Found.BottomLevel.IsValid()) {
            RhiDevice.MoveBottomLevelVertices(Found.BottomLevel, FirstVertices);
            RayScene.Builds.push_back({.BottomLevel = Found.BottomLevel, .Refit = true});
        }
        return Found.BottomLevel;
    }
    rhi::BottomLevelDescription Description{
        .VertexBuffer = AssetCache.GetVertexBuffer().GetHandle(),
        .VertexBufferCount = AssetCache.GetVertexCapacity(),
        .VertexStrideBytes = sizeof(asset::PbrStaticVertex),
        .IndexBuffer = AssetCache.GetIndexBuffer().GetHandle(),
        .AllowRefit = Deformed,
        .DebugName = "RaySceneMesh",
    };
    for (const auto& [Slice, FirstVertex] : std::views::zip(Slices, FirstVertices)) {
        Description.Geometries.push_back(
            rhi::BottomLevelGeometry{
                .FirstVertex = FirstVertex,
                .IndexOffsetBytes = static_cast<u64>(Slice.FirstIndex) * sizeof(u32),
                .IndexCount = Slice.IndexCount,
                .Opaque = !Slice.AlphaMask,
            }
        );
    }
    const rhi::AccelerationStructureHandle BottomLevel = RhiDevice.CreateBottomLevelAccelerationStructure(Description);
    Set.Meshes.push_back(RayMesh{.BottomLevel = BottomLevel, .LastUsedFrame = RenderedFrames});
    if (BottomLevel.IsValid()) {
        RayScene.Builds.push_back({.BottomLevel = BottomLevel});
    }
    return BottomLevel;
}

void Renderer::ImplState::ReleaseRayMeshes(u64 LastUsedBefore) {
    for (RayMeshSet& Set : RayScene.Meshes | std::views::values) {
        std::erase_if(Set.Meshes, [&](const RayMesh& Mesh) {
            if (Mesh.LastUsedFrame >= LastUsedBefore) {
                return false;
            }
            RhiDevice.DestroyAccelerationStructure(Mesh.BottomLevel);
            return true;
        });
    }
    std::erase_if(RayScene.Meshes, [](const auto& Entry) {
        return Entry.second.Meshes.empty();
    });
}

std::vector<RayMeshSlice> Renderer::ImplState::MakeRaySlices(std::span<const GpuInstanceData> Submeshes) const {
    std::vector<RayMeshSlice> Slices;
    Slices.reserve(Submeshes.size());
    for (const GpuInstanceData& Submesh : Submeshes) {
        Slices.push_back(
            RayMeshSlice{
                .FirstIndex = Submesh.FirstIndex,
                .IndexCount = Submesh.IndexCount,
                .AlphaMask = AssetCache.IsMaterialAlphaMask(Submesh.MaterialIndex),
                .Deformed = IsDeformed(Submesh),
            }
        );
    }
    return Slices;
}

// Only the GPU knows where the particles are: the pass that moves them writes the transform of each living one.
void Renderer::ImplState::AppendRayParticles(const FrameState& F) {
    for (const ParticleMeshInstanceRange& Range : Particles.MeshInstances) {
        if (Range.Particles == 0u) {
            continue;
        }
        const auto OneParticle = std::span(F.CpuInstances).subspan(Range.First, Range.PerParticle);
        const rhi::AccelerationStructureHandle BottomLevel = FindOrBuildRayMesh(OneParticle);
        for (u32 Particle = 0; Particle < Range.Particles; ++Particle) {
            RayScene.Instances.push_back(
                rhi::AccelerationStructureInstance{
                    .Transform = rhi::InactiveInstanceTransform,
                    .CustomIndex = Range.First + Particle * Range.PerParticle,
                    // Particles move like characters do, so probe rays pass through them too.
                    .Mask = static_cast<u8>(RayMaskMoving | RayMaskShadowCaster | RayMaskShadowCasterNoLightSource),
                    .BottomLevel = BottomLevel,
                }
            );
        }
    }
}

bool Renderer::ImplState::PrepareRayScene(const FrameState& F) {
    RayScene.Active = false;
    if (!RhiDevice.GetProperties().SupportsRayQuery ||
        (!F.RunScreenReflections && !F.RunSunVisibility && !F.RunRectLightVisibility && !WantsProbeGi())) {
        return true;
    }
    PLANA_PROFILE_SCOPE("Renderer::PrepareRayScene");

    if (AssetCache.GetGeometryRevision() != RayScene.GeometryRevision) {
        ReleaseRayMeshes(std::numeric_limits<u64>::max());
        RayScene.GeometryRevision = AssetCache.GetGeometryRevision();
    }
    ReleaseRayMeshes(RenderedFrames - std::min<u64>(RenderedFrames, UnusedFramesBeforeRelease));
    for (RayMeshSet& Set : RayScene.Meshes | std::views::values) {
        Set.TakenByCharacters = 0u;
    }
    RayScene.Builds.clear();
    RayScene.Instances.clear();
    const auto IsHit = [&](const GpuInstanceData& Instance) {
        // Only reflection and shadow rays hit characters, so probe rays alone need no structure for them.
        return (Instance.Flags & InstanceFlagsNotInRayScene) == 0u && Instance.IndexCount > 0u &&
            Instance.FirstCopy == 0xFFFFFFFFu && (!IsDeformed(Instance) || F.RaysHitCharacters);
    };
    // The submeshes of a character move together, so they share one structure: hits add the geometry index.
    const auto SharesStructure = [&](const GpuInstanceData& Left, const GpuInstanceData& Right) {
        return IsHit(Left) && IsHit(Right) && IsDeformed(Left) && IsDeformed(Right) &&
            RayMaskOf(Left) == RayMaskOf(Right) && Left.CameraRelativeModel == Right.CameraRelativeModel;
    };
    AppendRayParticles(F);
    u32 FirstInstance = 0;
    for (const auto Submeshes : F.CpuInstances | std::views::chunk_by(SharesStructure)) {
        if (IsHit(Submeshes.front())) {
            AppendRaySceneInstance(std::span(Submeshes), FirstInstance);
        }
        FirstInstance += static_cast<u32>(Submeshes.size());
    }
    if (!EnsureRaySceneTopLevel(static_cast<u32>(RayScene.Instances.size()))) {
        return false;
    }
    RayScene.Active = true;
    return true;
}

void Renderer::ImplState::AppendRaySceneInstance(std::span<const GpuInstanceData> Submeshes, u32 FirstInstance) {
    const GpuInstanceData& Instance = Submeshes.front();
    const rhi::AccelerationStructureHandle BottomLevel = FindOrBuildRayMesh(Submeshes);
    if (BottomLevel.IsValid()) {
        RayScene.Instances.push_back(
            rhi::AccelerationStructureInstance{
                .Transform = ToRowMajor3x4(Instance.CameraRelativeModel),
                .CustomIndex = FirstInstance,
                .Mask = RayMaskOf(Instance),
                .BottomLevel = BottomLevel,
            }
        );
    }
}

void Renderer::ImplState::AddRayScenePass() {
    if (!RayScene.Active) {
        return;
    }
    LastStats.RayMeshesBuilt =
        static_cast<u32>(std::ranges::count(RayScene.Builds, false, &rhi::BottomLevelBuild::Refit));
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
