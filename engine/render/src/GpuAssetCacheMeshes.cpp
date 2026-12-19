#include <algorithm>
#include <cstring>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "GpuAssetCacheState.h"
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
    // u64 is unsigned long on LP64 Linux, so `* 2ULL` would deduce unsigned long long against it.
    const u64 Desired = std::max<u64>(static_cast<u64>(CurrentCap) * 2u, Required + static_cast<u64>(MinSlack));
    OutNewCap = static_cast<u32>(std::min(Desired, MaxElements));
    return OutNewCap >= Required;
}

void GpuAssetCache::ImplState::RetireMeshRanges(const CachedGpuMesh& Mesh) {
    if (!Mesh.Uploaded) {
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
        (void)Device->ImmediateSubmit([&](rhi::CommandList& Command) {
            Command.BufferTransition(Handle, SteadyState, rhi::ResourceState::TransferSource);
            Command.CopyBuffer(Handle, NewBuffer, CopyBytes, 0, 0);
            Command.BufferTransition(NewBuffer, rhi::ResourceState::TransferDestination, SteadyState);
        });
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
    if (Found != Impl->MeshesByPath.end() && Found->second.Uploaded) {
        return Found->second.MorphTargetNames;
    }
    return {};
}

std::span<const f32> GpuAssetCache::FindMeshDefaultMorphWeights(std::string_view MeshLogicalPath) const noexcept {
    if (!IsInitialized() || MeshLogicalPath.empty()) {
        return {};
    }
    const auto Found = Impl->MeshesByPath.find(MeshLogicalPath);
    if (Found != Impl->MeshesByPath.end() && Found->second.Uploaded) {
        return Found->second.DefaultMorphWeights;
    }
    return {};
}

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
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
        MeshEntry.CpuLease.IsValid() ? Assets.GetMeshState(MeshEntry.CpuLease) : asset::AssetLoadState::Unloaded;
    if (State == asset::AssetLoadState::Unloaded) {
        MeshEntry.CpuLease = WaitIfLoading ? Assets.LoadMeshSync(Key) : Assets.LoadMeshAsync(Key);
    } else if (WaitIfLoading && State == asset::AssetLoadState::Loading) {
        Assets.Wait(MeshEntry.CpuLease);
    }

    if (!MeshEntry.Uploaded) {
        const asset::MeshAssetPtr CpuMesh = Assets.GetMesh(MeshEntry.CpuLease);
        if (!CpuMesh || CpuMesh->Vertices.empty() || CpuMesh->Indices.empty()) {
            return false;
        }

        const usize VertexBytes = CpuMesh->Vertices.size() * sizeof(asset::PbrStaticVertex);
        const usize IndexBytes = CpuMesh->Indices.size() * sizeof(u32);
        const usize ExtraBytes =
            CpuMesh->HasExtraAttributes() ? (CpuMesh->ExtraVertices.size() * sizeof(asset::ExtraMeshVertex)) : 0u;
        const usize SkinBytes =
            CpuMesh->HasSkinning() ? (CpuMesh->SkinVertices.size() * sizeof(asset::SkinnedVertexBinary)) : 0u;
        const usize MorphBytes =
            CpuMesh->HasMorphTargets() ? (CpuMesh->MorphDeltas.size() * sizeof(asset::MorphDeltaVertexBinary)) : 0u;
        const usize TotalMeshBytes = VertexBytes + IndexBytes + ExtraBytes + SkinBytes + MorphBytes;

        if (!Impl->CanAffordUpload(TotalMeshBytes, WaitIfLoading)) {
            return false;
        }

        const auto NeedVertices = static_cast<u32>(CpuMesh->Vertices.size());
        const auto NeedIndices = static_cast<u32>(CpuMesh->Indices.size());
        const auto NeedMorphDeltas = static_cast<u32>(CpuMesh->MorphDeltas.size());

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
                Impl->MorphArena.Free(MorphOffset, NeedMorphDeltas);
            }
            if (HasSkinAllocation) {
                Impl->SkinArena.Free(SkinOffset, NeedVertices);
            }
            if (HasExtraAllocation) {
                Impl->ExtraArena.Free(ExtraOffset, NeedVertices);
            }
            if (HasIndexAllocation) {
                Impl->IndexArena.Free(IndexOffset, NeedIndices);
            }
            if (HasVertexAllocation) {
                Impl->VertexArena.Free(VertexOffset, NeedVertices);
            }
        });

        if (!Impl->VertexArena.Allocate(NeedVertices, VertexOffset)) {
            u32 NewCap = 0u;
            if (!Impl->ComputeGrownArenaCapacity(
                    Impl->VertexArena.GetCapacity(),
                    Impl->VertexArena.GetHighWaterMark(),
                    NeedVertices,
                    65536u,
                    sizeof(asset::PbrStaticVertex),
                    false,
                    NewCap
                ) ||
                !Impl->GrowArenaBuffer(
                    Impl->VertexBuffer,
                    Impl->VertexArena.GetHighWaterMark(),
                    NewCap,
                    sizeof(asset::PbrStaticVertex),
                    VertexArenaUsage,
                    rhi::ResourceState::VertexAndIndexBuffer,
                    "GlobalPbrVertexArena",
                    &Impl->VertexBindlessIndex
                )) {
                return false;
            }
            Impl->VertexArena.GrowCapacity(NewCap);
            if (!Impl->VertexArena.Allocate(NeedVertices, VertexOffset)) {
                return false;
            }
        }
        HasVertexAllocation = true;

        if (!Impl->IndexArena.Allocate(NeedIndices, IndexOffset)) {
            u32 NewCap = 0u;
            if (!Impl->ComputeGrownArenaCapacity(
                    Impl->IndexArena.GetCapacity(),
                    Impl->IndexArena.GetHighWaterMark(),
                    NeedIndices,
                    131072u,
                    sizeof(u32),
                    false,
                    NewCap
                ) ||
                !Impl->GrowArenaBuffer(
                    Impl->IndexBuffer,
                    Impl->IndexArena.GetHighWaterMark(),
                    NewCap,
                    sizeof(u32),
                    IndexArenaUsage,
                    rhi::ResourceState::VertexAndIndexBuffer,
                    "GlobalPbrIndexArena",
                    &Impl->IndexBindlessIndex
                )) {
                return false;
            }
            Impl->IndexArena.GrowCapacity(NewCap);
            if (!Impl->IndexArena.Allocate(NeedIndices, IndexOffset)) {
                return false;
            }
        }
        HasIndexAllocation = true;

        if (CpuMesh->HasExtraAttributes()) {
            if (!Impl->ExtraArena.Allocate(NeedVertices, ExtraOffset)) {
                u32 NewCap = 0u;
                if (!Impl->ComputeGrownArenaCapacity(
                        Impl->ExtraArena.GetCapacity(),
                        Impl->ExtraArena.GetHighWaterMark(),
                        NeedVertices,
                        32768u,
                        sizeof(asset::ExtraMeshVertex),
                        true,
                        NewCap
                    ) ||
                    !Impl->GrowArenaBuffer(
                        Impl->ExtraVertexBuffer,
                        Impl->ExtraArena.GetHighWaterMark(),
                        NewCap,
                        sizeof(asset::ExtraMeshVertex),
                        rhi::BufferUsage::Storage | rhi::BufferUsage::ShaderDeviceAddress,
                        rhi::ResourceState::ShaderRead,
                        "GlobalExtraVertexArena",
                        &Impl->ExtraVertexBindlessIndex
                    )) {
                    return false;
                }
                Impl->ExtraArena.GrowCapacity(NewCap);
                if (!Impl->ExtraArena.Allocate(NeedVertices, ExtraOffset)) {
                    return false;
                }
            }
            HasExtraAllocation = true;
        }

        if (CpuMesh->HasSkinning()) {
            if (!Impl->SkinArena.Allocate(NeedVertices, SkinOffset)) {
                u32 NewCap = 0u;
                if (!Impl->ComputeGrownArenaCapacity(
                        Impl->SkinArena.GetCapacity(),
                        Impl->SkinArena.GetHighWaterMark(),
                        NeedVertices,
                        32768u,
                        sizeof(asset::SkinnedVertexBinary),
                        true,
                        NewCap
                    ) ||
                    !Impl->GrowArenaBuffer(
                        Impl->SkinVertexBuffer,
                        Impl->SkinArena.GetHighWaterMark(),
                        NewCap,
                        sizeof(asset::SkinnedVertexBinary),
                        rhi::BufferUsage::Storage | rhi::BufferUsage::ShaderDeviceAddress,
                        rhi::ResourceState::ShaderRead,
                        "GlobalSkinVertexArena",
                        &Impl->SkinVertexBindlessIndex
                    )) {
                    return false;
                }
                Impl->SkinArena.GrowCapacity(NewCap);
                if (!Impl->SkinArena.Allocate(NeedVertices, SkinOffset)) {
                    return false;
                }
            }
            HasSkinAllocation = true;
        }

        if (CpuMesh->HasMorphTargets()) {
            if (!Impl->MorphArena.Allocate(NeedMorphDeltas, MorphOffset)) {
                u32 NewCap = 0u;
                if (!Impl->ComputeGrownArenaCapacity(
                        Impl->MorphArena.GetCapacity(),
                        Impl->MorphArena.GetHighWaterMark(),
                        NeedMorphDeltas,
                        32768u,
                        sizeof(asset::MorphDeltaVertexBinary),
                        true,
                        NewCap
                    ) ||
                    !Impl->GrowArenaBuffer(
                        Impl->MorphDeltaBuffer,
                        Impl->MorphArena.GetHighWaterMark(),
                        NewCap,
                        sizeof(asset::MorphDeltaVertexBinary),
                        rhi::BufferUsage::Storage | rhi::BufferUsage::ShaderDeviceAddress,
                        rhi::ResourceState::ShaderRead,
                        "GlobalMorphDeltaArena",
                        &Impl->MorphDeltaBindlessIndex
                    )) {
                    return false;
                }
                Impl->MorphArena.GrowCapacity(NewCap);
                if (!Impl->MorphArena.Allocate(NeedMorphDeltas, MorphOffset)) {
                    return false;
                }
            }
            HasMorphAllocation = true;
        }

        if (!Impl->Device->UploadBufferData(
                Impl->VertexBuffer,
                CpuMesh->Vertices.data(),
                VertexBytes,
                static_cast<usize>(VertexOffset) * sizeof(asset::PbrStaticVertex)
            ) ||
            !Impl->Device->UploadBufferData(
                Impl->IndexBuffer,
                CpuMesh->Indices.data(),
                IndexBytes,
                static_cast<usize>(IndexOffset) * sizeof(u32)
            )) {
            return false;
        }

        if (CpuMesh->HasExtraAttributes()) {
            if (!Impl->Device->UploadBufferData(
                    Impl->ExtraVertexBuffer,
                    CpuMesh->ExtraVertices.data(),
                    ExtraBytes,
                    static_cast<usize>(ExtraOffset) * sizeof(asset::ExtraMeshVertex)
                )) {
                return false;
            }
        }

        if (CpuMesh->HasSkinning()) {
            if (!Impl->Device->UploadBufferData(
                    Impl->SkinVertexBuffer,
                    CpuMesh->SkinVertices.data(),
                    SkinBytes,
                    static_cast<usize>(SkinOffset) * sizeof(asset::SkinnedVertexBinary)
                )) {
                return false;
            }
        }

        if (CpuMesh->HasMorphTargets()) {
            if (!Impl->Device->UploadBufferData(
                    Impl->MorphDeltaBuffer,
                    CpuMesh->MorphDeltas.data(),
                    MorphBytes,
                    static_cast<usize>(MorphOffset) * sizeof(asset::MorphDeltaVertexBinary)
                )) {
                return false;
            }
        }

        UploadCommitted = true;

        MeshEntry.VertexOffset = VertexOffset;
        MeshEntry.VertexCount = NeedVertices;
        MeshEntry.ExtraOffset = ExtraOffset;
        MeshEntry.ExtraCount = CpuMesh->HasExtraAttributes() ? NeedVertices : 0u;
        MeshEntry.SkinOffset = SkinOffset;
        MeshEntry.SkinCount = CpuMesh->HasSkinning() ? NeedVertices : 0u;
        MeshEntry.MorphOffset = MorphOffset;
        MeshEntry.MorphCount = CpuMesh->HasMorphTargets() ? NeedMorphDeltas : 0u;
        MeshEntry.IndexOffset = IndexOffset;
        MeshEntry.IndexCount = NeedIndices;
        MeshEntry.MaterialSlotPaths = CpuMesh->MaterialSlotPaths;
        MeshEntry.MorphTargetNames = CpuMesh->MorphTargetNames;
        MeshEntry.DefaultMorphWeights = CpuMesh->DefaultMorphWeights;
        MeshEntry.Submeshes.clear();
        MeshEntry.Submeshes.reserve(CpuMesh->Submeshes.size());

        const core::Vec3 WholeMeshCenter{
            CpuMesh->Header.BoundingSphere[0],
            CpuMesh->Header.BoundingSphere[1],
            CpuMesh->Header.BoundingSphere[2]
        };
        const f32 WholeMeshRadius =
            std::max(0.50f, CpuMesh->Header.BoundingSphere[3] * (CpuMesh->HasSkinning() ? 1.10f : 1.0f));

        for (const asset::SubmeshBinaryDescription& Sub : CpuMesh->Submeshes) {
            GpuSubmeshDrawSlice Slice{};
            Slice.FirstIndex = IndexOffset + Sub.Lods[0].FirstIndex;
            Slice.IndexCount = Sub.Lods[0].IndexCount;
            Slice.BaseVertex = static_cast<i32>(VertexOffset + Sub.BaseVertex);
            Slice.ExtraVertexBase = ExtraOffset + Sub.BaseVertex;
            Slice.SkinVertexBase = SkinOffset + Sub.BaseVertex;
            Slice.MorphDeltaBase = MorphOffset + Sub.BaseVertex;
            Slice.MorphVertexStride = NeedVertices;
            Slice.MorphTargetCount = CpuMesh->HasMorphTargets() ? CpuMesh->Header.MorphTargetCount : 0u;
            Slice.MaterialIndex = Sub.MaterialSlot;
            Slice.VertexFlags = CpuMesh->Header.VertexFlags;
            Slice.LodCount = std::clamp(Sub.LodCount, 1u, 4u);
            for (u32 LodIndex = 0; LodIndex < 4u; ++LodIndex) {
                const u32 SourceLod = std::min(LodIndex, Slice.LodCount - 1u);
                Slice.Lods[LodIndex] = GpuLodDrawRange{
                    .FirstIndex = IndexOffset + Sub.Lods[SourceLod].FirstIndex,
                    .IndexCount = Sub.Lods[SourceLod].IndexCount,
                    .ScreenError = Sub.Lods[SourceLod].ScreenError,
                };
            }
            if (CpuMesh->HasSkinning()) {
                Slice.LocalSphereCenter = WholeMeshCenter;
                Slice.LocalSphereRadius = std::max(WholeMeshRadius, Sub.BoundingSphere[3]);
            } else {
                Slice.LocalSphereCenter =
                    core::Vec3{Sub.BoundingSphere[0], Sub.BoundingSphere[1], Sub.BoundingSphere[2]};
                Slice.LocalSphereRadius = std::max(0.01f, Sub.BoundingSphere[3]);
            }
            MeshEntry.Submeshes.push_back(Slice);
        }

        MeshEntry.Uploaded = true;
        Impl->FrameUploadedBytes += TotalMeshBytes;
        Impl->TotalUploadedBytes += TotalMeshBytes;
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
