#include "RendererState.h"

namespace plana::render {

namespace {

constexpr u32 InstanceFlagsNotInRayScene = interop::InstanceFlagHasSkinning | interop::InstanceFlagHasMorph |
    interop::InstanceFlagAlphaBlend | interop::InstanceFlagParticle;

[[nodiscard]] std::array<f32, 12> ToRowMajor3x4(const core::Mat4& Model) {
    const core::Mat4 Rows = glm::transpose(Model);
    std::array<f32, 12> Result{};
    std::memcpy(Result.data(), &Rows[0][0], sizeof(Result));
    return Result;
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

rhi::AccelerationStructureHandle Renderer::ImplState::FindOrCreateBottomLevel(const RayMeshSlice& Slice) {
    if (const auto Found = RayScene.BottomLevels.find(Slice); Found != RayScene.BottomLevels.end()) {
        return Found->second;
    }
    const u32 VertexCapacity = AssetCache.GetVertexCapacity();
    if (Slice.BaseVertex < 0 || std::cmp_greater_equal(Slice.BaseVertex, VertexCapacity)) {
        return {};
    }
    const rhi::AccelerationStructureHandle BottomLevel = RhiDevice.CreateBottomLevelAccelerationStructure(
        rhi::BottomLevelGeometryDescription{
            .VertexBuffer = AssetCache.GetVertexBuffer(),
            .VertexOffsetBytes = static_cast<u64>(Slice.BaseVertex) * sizeof(asset::PbrStaticVertex),
            .VertexStrideBytes = sizeof(asset::PbrStaticVertex),
            .VertexCount = VertexCapacity - static_cast<u32>(Slice.BaseVertex),
            .IndexBuffer = AssetCache.GetIndexBuffer(),
            .IndexOffsetBytes = static_cast<u64>(Slice.FirstIndex) * sizeof(u32),
            .IndexCount = Slice.IndexCount,
            .DebugName = "RaySceneMesh",
        }
    );
    RayScene.BottomLevels.emplace(Slice, BottomLevel);
    if (BottomLevel.IsValid()) {
        RayScene.PendingBottomLevelBuilds.push_back(BottomLevel);
    }
    return BottomLevel;
}

void Renderer::ImplState::ReleaseBottomLevels() {
    for (const auto& [Slice, BottomLevel] : RayScene.BottomLevels) {
        if (BottomLevel.IsValid()) {
            RhiDevice.DestroyAccelerationStructure(BottomLevel);
        }
    }
    RayScene.BottomLevels.clear();
    RayScene.PendingBottomLevelBuilds.clear();
}

bool Renderer::ImplState::PrepareRayScene(const FrameState& F) {
    RayScene.Active = false;
    if (!RhiDevice.GetProperties().SupportsRayQuery || (!F.RunScreenReflections && !WantsProbeGi(F))) {
        return true;
    }
    PLANA_PROFILE_SCOPE("Renderer::PrepareRayScene");

    if (AssetCache.GetGeometryRevision() != RayScene.GeometryRevision) {
        ReleaseBottomLevels();
        RayScene.GeometryRevision = AssetCache.GetGeometryRevision();
    }
    RayScene.Instances.clear();
    for (u32 InstanceIndex = 0; InstanceIndex < static_cast<u32>(F.CpuInstances.size()); ++InstanceIndex) {
        const GpuInstanceData& Instance = F.CpuInstances[InstanceIndex];
        if ((Instance.Flags & InstanceFlagsNotInRayScene) != 0u || Instance.IndexCount == 0u) {
            continue;
        }
        const rhi::AccelerationStructureHandle BottomLevel = FindOrCreateBottomLevel(
            RayMeshSlice{
                .FirstIndex = Instance.FirstIndex,
                .IndexCount = Instance.IndexCount,
                .BaseVertex = Instance.BaseVertex
            }
        );
        if (!BottomLevel.IsValid()) {
            continue;
        }
        RayScene.Instances.push_back(
            rhi::AccelerationStructureInstance{
                .Transform = ToRowMajor3x4(Instance.CameraRelativeModel),
                .CustomIndex = InstanceIndex,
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
        [](RenderGraph::PassBuilder& Builder) {
            Builder.MarkSideEffect();
        },
        [this](rhi::CommandList& PassCommand) {
            for (const rhi::AccelerationStructureHandle BottomLevel : RayScene.PendingBottomLevelBuilds) {
                PassCommand.BuildBottomLevelAccelerationStructure(BottomLevel);
            }
            RayScene.PendingBottomLevelBuilds.clear();
            PassCommand.BuildTopLevelAccelerationStructure(RayScene.TopLevel, RayScene.Instances);
        }
    );
}

}  // namespace plana::render
