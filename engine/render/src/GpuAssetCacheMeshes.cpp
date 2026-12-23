#include <algorithm>
#include <cstring>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "GpuAssetCacheState.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/core/ScopeExit.h"

namespace plana::render {

bool GpuAssetCache::ImplState::ComputeGrownArenaCapacity(
    u32 CurrentCap,
    u32 UsedCount,
    u32 NeedCount,
    u32 MinSlack,
    usize ElementBytes,
    bool IsStorageBuffer,
    u32& OutNewCap
) const noexcept {
    u64 MaxElements = static_cast<u64>(std::numeric_limits<u32>::max());
    if (IsStorageBuffer && Device != nullptr) {
        const u64 MaxStorageBytes = std::max<u64>(1ULL, Device->GetProperties().MaxStorageBufferRange);
        MaxElements = std::min(MaxElements, MaxStorageBytes / std::max<u64>(1ULL, ElementBytes));
    }
    const u64 Required = static_cast<u64>(UsedCount) + static_cast<u64>(NeedCount);
    if (Required > MaxElements) {
        return false;
    }
    const u64 Desired = std::max<u64>(static_cast<u64>(CurrentCap) * 2u, Required + static_cast<u64>(MinSlack));
    OutNewCap = static_cast<u32>(std::min(Desired, MaxElements));
    return OutNewCap >= Required;
}

void GpuAssetCache::ImplState::RetireMeshRanges(const CachedGpuMesh& Mesh) {
    if (!Mesh.UploadedFrom.IsValid()) {
        return;
    }
    const DeferredArenaFreeEntry Ranges{
        .RetireTimelineValue = Device->GetSafeRetireTimelineValue(),
        .VertexOffset = Mesh.VertexOffset,
        .VertexCount = Mesh.VertexCount,
        .IndexOffset = Mesh.IndexOffset,
        .IndexCount = Mesh.IndexCount,
        .ExtraOffset = Mesh.ExtraOffset,
        .ExtraCount = Mesh.ExtraCount,
        .SkinOffset = Mesh.SkinOffset,
        .SkinCount = Mesh.SkinCount,
        .MorphOffset = Mesh.MorphOffset,
        .MorphCount = Mesh.MorphCount,
    };
    PendingArenaFrees.push_back(Ranges);
    DrainCompletedArenaFrees();
}

void GpuAssetCache::ImplState::DrainCompletedArenaFrees() {
    if (Device == nullptr || PendingArenaFrees.empty()) {
        return;
    }
    const u64 CompletedValue = Device->GetCompletedTimelineValue();
    std::erase_if(PendingArenaFrees, [&](const DeferredArenaFreeEntry& Item) {
        if (CompletedValue < Item.RetireTimelineValue) {
            return false;
        }
        if (Item.VertexCount > 0 || Item.IndexCount > 0) {
            ++GeometryRevision;
        }
        if (Item.VertexCount > 0) {
            VertexArena.Free(Item.VertexOffset, Item.VertexCount);
        }
        if (Item.IndexCount > 0) {
            IndexArena.Free(Item.IndexOffset, Item.IndexCount);
        }
        if (Item.ExtraCount > 0) {
            ExtraArena.Free(Item.ExtraOffset, Item.ExtraCount);
        }
        if (Item.SkinCount > 0) {
            SkinArena.Free(Item.SkinOffset, Item.SkinCount);
        }
        if (Item.MorphCount > 0) {
            MorphArena.Free(Item.MorphOffset, Item.MorphCount);
        }
        return true;
    });
}

bool GpuAssetCache::ImplState::GrowArenaBuffer(
    rhi::BufferHandle& Handle,
    u32 OldUsedCount,
    u32 NewCapacityCount,
    usize ElementBytes,
    rhi::BufferUsage Usage,
    rhi::ResourceState SteadyState,
    const char* DebugName,
    u32* OptionalBindlessSlot
) {
    const rhi::BufferHandle NewBuffer = Device->CreateBuffer(
        rhi::BufferDescription{
            .SizeBytes = static_cast<u64>(NewCapacityCount) * ElementBytes,
            .Usage = Usage | rhi::BufferUsage::StagingSource,
            .Memory = rhi::MemoryUsage::GpuOnly,
            .DebugName = DebugName,
        }
    );
    if (!NewBuffer.IsValid()) {
        return false;
    }

    if (Handle.IsValid() && OldUsedCount > 0) {
        const u64 CopyBytes = static_cast<u64>(OldUsedCount) * ElementBytes;
        const bool Copied = Device->ImmediateSubmit([&](rhi::CommandList& Command) {
            Command.BufferTransition(Handle, SteadyState, rhi::ResourceState::TransferSource);
            Command.CopyBuffer(Handle, NewBuffer, CopyBytes, 0, 0);
            Command.BufferTransition(NewBuffer, rhi::ResourceState::TransferDestination, SteadyState);
        });
        if (!Copied) {
            Device->DestroyBuffer(NewBuffer);
            return false;
        }
    }

    if (OptionalBindlessSlot != nullptr) {
        if (*OptionalBindlessSlot != rhi::Device::InvalidBindlessIndex) {
            Device->UnregisterBindlessStorageBuffer(*OptionalBindlessSlot);
        }
        *OptionalBindlessSlot = Device->RegisterBindlessStorageBuffer(NewBuffer);
    }

    if (Handle.IsValid()) {
        Device->DestroyBuffer(Handle);
    }
    Handle = NewBuffer;
    return true;
}

std::span<const std::string> GpuAssetCache::FindMeshMorphTargetNames(std::string_view MeshLogicalPath) const noexcept {
    if (!IsInitialized() || MeshLogicalPath.empty()) {
        return {};
    }
    const auto Found = Impl->MeshesByPath.find(MeshLogicalPath);
    if (Found != Impl->MeshesByPath.end() && Found->second.UploadedFrom.IsValid()) {
        return Found->second.MorphTargetNames;
    }
    return {};
}

std::span<const f32> GpuAssetCache::FindMeshDefaultMorphWeights(std::string_view MeshLogicalPath) const noexcept {
    if (!IsInitialized() || MeshLogicalPath.empty()) {
        return {};
    }
    const auto Found = Impl->MeshesByPath.find(MeshLogicalPath);
    if (Found != Impl->MeshesByPath.end() && Found->second.UploadedFrom.IsValid()) {
        return Found->second.DefaultMorphWeights;
    }
    return {};
}

namespace {

constexpr ArenaGrowth VertexArenaGrowth{
    .MinSlack = 65536u,
    .ElementBytes = sizeof(asset::PbrStaticVertex),
    .IsStorageBuffer = false,
    .Usage = VertexArenaUsage,
    .SteadyState = rhi::ResourceState::VertexAndIndexBuffer,
    .DebugName = "GlobalPbrVertexArena",
};
constexpr ArenaGrowth IndexArenaGrowth{
    .MinSlack = 131072u,
    .ElementBytes = sizeof(u32),
    .IsStorageBuffer = false,
    .Usage = IndexArenaUsage,
    .SteadyState = rhi::ResourceState::VertexAndIndexBuffer,
    .DebugName = "GlobalPbrIndexArena",
};
constexpr ArenaGrowth ExtraArenaGrowth{
    .MinSlack = 32768u,
    .ElementBytes = sizeof(asset::ExtraMeshVertex),
    .IsStorageBuffer = true,
    .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::ShaderDeviceAddress,
    .SteadyState = rhi::ResourceState::ShaderRead,
    .DebugName = "GlobalExtraVertexArena",
};
constexpr ArenaGrowth SkinArenaGrowth{
    .MinSlack = 32768u,
    .ElementBytes = sizeof(asset::SkinnedVertexBinary),
    .IsStorageBuffer = true,
    .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::ShaderDeviceAddress,
    .SteadyState = rhi::ResourceState::ShaderRead,
    .DebugName = "GlobalSkinVertexArena",
};
constexpr ArenaGrowth MorphArenaGrowth{
    .MinSlack = 32768u,
    .ElementBytes = sizeof(asset::MorphDeltaVertexBinary),
    .IsStorageBuffer = true,
    .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::ShaderDeviceAddress,
    .SteadyState = rhi::ResourceState::ShaderRead,
    .DebugName = "GlobalMorphDeltaArena",
};

std::vector<GpuSubmeshDrawSlice> MakeSubmeshDrawSlices(
    const asset::MeshAssetData& CpuMesh,
    const CachedGpuMesh& Entry
) {
    std::vector<GpuSubmeshDrawSlice> Slices;
    Slices.reserve(CpuMesh.Submeshes.size());

    const core::Vec3 WholeMeshCenter{
        CpuMesh.Header.BoundingSphere[0],
        CpuMesh.Header.BoundingSphere[1],
        CpuMesh.Header.BoundingSphere[2]
    };
    const f32 WholeMeshRadius =
        std::max(0.50f, CpuMesh.Header.BoundingSphere[3] * (CpuMesh.HasSkinning() ? 1.10f : 1.0f));

    for (const asset::SubmeshBinaryDescription& Sub : CpuMesh.Submeshes) {
        GpuSubmeshDrawSlice Slice{};
        Slice.FirstIndex = Entry.IndexOffset + Sub.Lods[0].FirstIndex;
        Slice.IndexCount = Sub.Lods[0].IndexCount;
        Slice.BaseVertex = static_cast<i32>(Entry.VertexOffset + Sub.BaseVertex);
        Slice.VertexCount = Sub.VertexCount;
        Slice.ExtraVertexBase = Entry.ExtraOffset + Sub.BaseVertex;
        Slice.SkinVertexBase = Entry.SkinOffset + Sub.BaseVertex;
        Slice.MorphDeltaBase = Entry.MorphOffset + Sub.BaseVertex;
        Slice.MorphVertexStride = Entry.VertexCount;
        Slice.MorphTargetCount = CpuMesh.HasMorphTargets() ? CpuMesh.Header.MorphTargetCount : 0u;
        Slice.MaterialIndex = Sub.MaterialSlot;
        Slice.VertexFlags = CpuMesh.Header.VertexFlags;
        Slice.LodCount = std::clamp(Sub.LodCount, 1u, 4u);
        for (u32 LodIndex = 0; LodIndex < 4u; ++LodIndex) {
            const u32 SourceLod = std::min(LodIndex, Slice.LodCount - 1u);
            Slice.Lods[LodIndex] = GpuLodDrawRange{
                .FirstIndex = Entry.IndexOffset + Sub.Lods[SourceLod].FirstIndex,
                .IndexCount = Sub.Lods[SourceLod].IndexCount,
                .ScreenError = Sub.Lods[SourceLod].ScreenError,
            };
        }
        if (CpuMesh.HasSkinning()) {
            Slice.LocalSphereCenter = WholeMeshCenter;
            Slice.LocalSphereRadius = std::max(WholeMeshRadius, Sub.BoundingSphere[3]);
        } else {
            Slice.LocalSphereCenter = core::Vec3{Sub.BoundingSphere[0], Sub.BoundingSphere[1], Sub.BoundingSphere[2]};
            Slice.LocalSphereRadius = std::max(0.01f, Sub.BoundingSphere[3]);
        }
        Slices.push_back(Slice);
    }
    return Slices;
}

}  // namespace

bool GpuAssetCache::ImplState::AllocateGrowing(
    LinearWithFreeListAllocator& Arena,
    rhi::BufferHandle& Buffer,
    u32* BindlessSlot,
    const ArenaGrowth& Growth,
    u32 Count,
    u32& OutOffset
) {
    if (Arena.Allocate(Count, OutOffset)) {
        return true;
    }
    u32 NewCap = 0u;
    if (!ComputeGrownArenaCapacity(
            Arena.GetCapacity(),
            Arena.GetHighWaterMark(),
            Count,
            Growth.MinSlack,
            Growth.ElementBytes,
            Growth.IsStorageBuffer,
            NewCap
        ) ||
        !GrowArenaBuffer(
            Buffer,
            Arena.GetHighWaterMark(),
            NewCap,
            Growth.ElementBytes,
            Growth.Usage,
            Growth.SteadyState,
            Growth.DebugName,
            BindlessSlot
        )) {
        return false;
    }
    Arena.GrowCapacity(NewCap);
    return Arena.Allocate(Count, OutOffset);
}

std::optional<u32> GpuAssetCache::ReserveDeformedVertices(u32 VertexCount) {
    if (!IsInitialized()) {
        return std::nullopt;
    }
    RangeBlock& Block = Impl->DeformedVertices;
    if (VertexCount <= Block.Count) {
        return Block.Offset;
    }
    const u32 Count = VertexCount + VertexCount / 2u;
    u32 Offset = 0;
    if (!Impl->AllocateGrowing(
            Impl->VertexArena,
            Impl->VertexBuffer,
            &Impl->VertexBindlessIndex,
            VertexArenaGrowth,
            Count,
            Offset
        )) {
        PLANA_LOG_ERROR("No room for {} deformed vertices in the vertex buffer", VertexCount);
        return std::nullopt;
    }
    if (Block.Count > 0u) {
        Impl->PendingArenaFrees.push_back(
            DeferredArenaFreeEntry{
                .RetireTimelineValue = Impl->Device->GetSafeRetireTimelineValue(),
                .VertexOffset = Block.Offset,
                .VertexCount = Block.Count,
            }
        );
    }
    Block = RangeBlock{.Offset = Offset, .Count = Count};
    return Offset;
}

bool GpuAssetCache::ImplState::UploadCookedMesh(
    CachedGpuMesh& MeshEntry,
    const asset::MeshAssetData& CpuMesh,
    bool ForceImmediate
) {
    const usize VertexBytes = CpuMesh.Vertices.size() * sizeof(asset::PbrStaticVertex);
    const usize IndexBytes = CpuMesh.Indices.size() * sizeof(u32);
    const usize ExtraBytes =
        CpuMesh.HasExtraAttributes() ? (CpuMesh.ExtraVertices.size() * sizeof(asset::ExtraMeshVertex)) : 0u;
    const usize SkinBytes =
        CpuMesh.HasSkinning() ? (CpuMesh.SkinVertices.size() * sizeof(asset::SkinnedVertexBinary)) : 0u;
    const usize MorphBytes =
        CpuMesh.HasMorphTargets() ? (CpuMesh.MorphDeltas.size() * sizeof(asset::MorphDeltaVertexBinary)) : 0u;
    const usize TotalMeshBytes = VertexBytes + IndexBytes + ExtraBytes + SkinBytes + MorphBytes;

    if (!CanAffordUpload(TotalMeshBytes, ForceImmediate)) {
        return false;
    }

    const auto NeedVertices = static_cast<u32>(CpuMesh.Vertices.size());
    const auto NeedIndices = static_cast<u32>(CpuMesh.Indices.size());
    const auto NeedMorphDeltas = static_cast<u32>(CpuMesh.MorphDeltas.size());

    u32 VertexOffset = 0;
    u32 IndexOffset = 0;
    u32 ExtraOffset = 0;
    u32 SkinOffset = 0;
    u32 MorphOffset = 0;
    bool HasVertexAllocation = false;
    bool HasIndexAllocation = false;
    bool HasExtraAllocation = false;
    bool HasSkinAllocation = false;
    bool HasMorphAllocation = false;
    bool UploadCommitted = false;

    const core::ScopeExit Rollback([&]() noexcept {
        if (UploadCommitted) {
            return;
        }
        if (HasMorphAllocation) {
            MorphArena.Free(MorphOffset, NeedMorphDeltas);
        }
        if (HasSkinAllocation) {
            SkinArena.Free(SkinOffset, NeedVertices);
        }
        if (HasExtraAllocation) {
            ExtraArena.Free(ExtraOffset, NeedVertices);
        }
        if (HasIndexAllocation) {
            IndexArena.Free(IndexOffset, NeedIndices);
        }
        if (HasVertexAllocation) {
            VertexArena.Free(VertexOffset, NeedVertices);
        }
    });

    if (!AllocateGrowing(
            VertexArena,
            VertexBuffer,
            &VertexBindlessIndex,
            VertexArenaGrowth,
            NeedVertices,
            VertexOffset
        )) {
        return false;
    }
    HasVertexAllocation = true;
    if (!AllocateGrowing(IndexArena, IndexBuffer, &IndexBindlessIndex, IndexArenaGrowth, NeedIndices, IndexOffset)) {
        return false;
    }
    HasIndexAllocation = true;
    if (CpuMesh.HasExtraAttributes()) {
        if (!AllocateGrowing(
                ExtraArena,
                ExtraVertexBuffer,
                &ExtraVertexBindlessIndex,
                ExtraArenaGrowth,
                NeedVertices,
                ExtraOffset
            )) {
            return false;
        }
        HasExtraAllocation = true;
    }
    if (CpuMesh.HasSkinning()) {
        if (!AllocateGrowing(
                SkinArena,
                SkinVertexBuffer,
                &SkinVertexBindlessIndex,
                SkinArenaGrowth,
                NeedVertices,
                SkinOffset
            )) {
            return false;
        }
        HasSkinAllocation = true;
    }
    if (CpuMesh.HasMorphTargets()) {
        if (!AllocateGrowing(
                MorphArena,
                MorphDeltaBuffer,
                &MorphDeltaBindlessIndex,
                MorphArenaGrowth,
                NeedMorphDeltas,
                MorphOffset
            )) {
            return false;
        }
        HasMorphAllocation = true;
    }

    if (!Device->UploadBufferData(
            VertexBuffer,
            CpuMesh.Vertices.data(),
            VertexBytes,
            static_cast<usize>(VertexOffset) * sizeof(asset::PbrStaticVertex)
        ) ||
        !Device->UploadBufferData(
            IndexBuffer,
            CpuMesh.Indices.data(),
            IndexBytes,
            static_cast<usize>(IndexOffset) * sizeof(u32)
        )) {
        return false;
    }
    if (CpuMesh.HasExtraAttributes() &&
        !Device->UploadBufferData(
            ExtraVertexBuffer,
            CpuMesh.ExtraVertices.data(),
            ExtraBytes,
            static_cast<usize>(ExtraOffset) * sizeof(asset::ExtraMeshVertex)
        )) {
        return false;
    }
    if (CpuMesh.HasSkinning() &&
        !Device->UploadBufferData(
            SkinVertexBuffer,
            CpuMesh.SkinVertices.data(),
            SkinBytes,
            static_cast<usize>(SkinOffset) * sizeof(asset::SkinnedVertexBinary)
        )) {
        return false;
    }
    if (CpuMesh.HasMorphTargets() &&
        !Device->UploadBufferData(
            MorphDeltaBuffer,
            CpuMesh.MorphDeltas.data(),
            MorphBytes,
            static_cast<usize>(MorphOffset) * sizeof(asset::MorphDeltaVertexBinary)
        )) {
        return false;
    }

    UploadCommitted = true;
    RetireMeshRanges(MeshEntry);

    MeshEntry.VertexOffset = VertexOffset;
    MeshEntry.VertexCount = NeedVertices;
    MeshEntry.ExtraOffset = ExtraOffset;
    MeshEntry.ExtraCount = CpuMesh.HasExtraAttributes() ? NeedVertices : 0u;
    MeshEntry.SkinOffset = SkinOffset;
    MeshEntry.SkinCount = CpuMesh.HasSkinning() ? NeedVertices : 0u;
    MeshEntry.MorphOffset = MorphOffset;
    MeshEntry.MorphCount = CpuMesh.HasMorphTargets() ? NeedMorphDeltas : 0u;
    MeshEntry.IndexOffset = IndexOffset;
    MeshEntry.IndexCount = NeedIndices;
    MeshEntry.MaterialSlotPaths = CpuMesh.MaterialSlotPaths;
    MeshEntry.MorphTargetNames = CpuMesh.MorphTargetNames;
    MeshEntry.DefaultMorphWeights = CpuMesh.DefaultMorphWeights;
    MeshEntry.Submeshes = MakeSubmeshDrawSlices(CpuMesh, MeshEntry);

    MeshEntry.UploadedFrom = MeshEntry.CpuLease.Get();
    FrameUploadedBytes += TotalMeshBytes;
    TotalUploadedBytes += TotalMeshBytes;
    return true;
}

bool GpuAssetCache::ResolveCookedMesh(
    asset::AssetManager& Assets,
    std::string_view MeshLogicalPath,
    std::string_view MaterialOverridePath,
    bool WaitIfLoading,
    std::vector<GpuSubmeshDrawSlice>& OutSlices
) {
    PLANA_PROFILE_SCOPE("GpuAssetCache::ResolveCookedMesh");
    OutSlices.clear();
    if (!IsInitialized() || MeshLogicalPath.empty()) {
        return false;
    }

    const std::string Key(MeshLogicalPath);
    auto& MeshEntry = Impl->MeshesByPath[Key];
    MeshEntry.LastUseMark = Impl->UseMark;
    const asset::AssetLoadState State =
        MeshEntry.CpuLease.IsValid() ? Assets.GetMeshState(MeshEntry.CpuLease.Get()) : asset::AssetLoadState::Unloaded;
    if (State == asset::AssetLoadState::Unloaded) {
        MeshEntry.CpuLease = WaitIfLoading ? Assets.LoadMeshSync(Key) : Assets.LoadMeshAsync(Key);
    } else if (WaitIfLoading && State == asset::AssetLoadState::Loading) {
        Assets.Wait(MeshEntry.CpuLease.Get());
    }

    if (!MeshEntry.UploadedFrom.IsValid() || MeshEntry.UploadedFrom != MeshEntry.CpuLease.Get()) {
        const asset::MeshAssetPtr CpuMesh = Assets.GetMesh(MeshEntry.CpuLease.Get());
        const bool Uploaded = CpuMesh != nullptr && !CpuMesh->Vertices.empty() && !CpuMesh->Indices.empty() &&
            Impl->UploadCookedMesh(MeshEntry, *CpuMesh, WaitIfLoading);
        if (!Uploaded && !MeshEntry.UploadedFrom.IsValid()) {
            return false;
        }
    }

    OutSlices = MeshEntry.Submeshes;
    for (GpuSubmeshDrawSlice& Slice : OutSlices) {
        std::string_view TargetMaterialPath = MaterialOverridePath;
        if (TargetMaterialPath.empty() && Slice.MaterialIndex < MeshEntry.MaterialSlotPaths.size()) {
            TargetMaterialPath = MeshEntry.MaterialSlotPaths[Slice.MaterialIndex];
        }
        Slice.MaterialIndex = Impl->ResolveMaterialIndex(Assets, TargetMaterialPath, WaitIfLoading);
        if (Slice.MaterialIndex < Impl->MaterialCpuTable.size()) {
            const u32 MaterialFlags = Impl->MaterialCpuTable[Slice.MaterialIndex].MaterialFlags;
            Slice.DoubleSided = (MaterialFlags & interop::MaterialFlagDoubleSided) != 0u;
            Slice.AlphaBlend = (MaterialFlags & interop::MaterialFlagAlphaBlend) != 0u;
        }
    }

    return true;
}

}  // namespace plana::render
