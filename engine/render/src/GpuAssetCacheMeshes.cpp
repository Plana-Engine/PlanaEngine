#include <algorithm>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "GpuAssetCacheState.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"

namespace plana::render {

namespace {

// The vertices of a level lie before those that only finer levels use.
[[nodiscard]] u32 CountLodVertices(std::span<const u32> Indices, const asset::MeshLodSliceBinary& Lod) {
    const auto Used = Indices.subspan(Lod.FirstIndex, Lod.IndexCount);
    return Used.empty() ? 0u : std::ranges::max(Used) + 1u;
}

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

    const bool Deformable = CpuMesh.HasSkinning() || CpuMesh.HasMorphTargets();
    for (const asset::SubmeshBinaryDescription& Sub : CpuMesh.Submeshes) {
        GpuSubmeshDrawSlice Slice{};
        Slice.FirstIndex = Entry.Indices.Offset + Sub.Lods[0].FirstIndex;
        Slice.IndexCount = Sub.Lods[0].IndexCount;
        Slice.BaseVertex = static_cast<i32>(Entry.Vertices.Offset + Sub.BaseVertex);
        Slice.ExtraVertexBase = Entry.ExtraVertices.Offset + Sub.BaseVertex;
        Slice.SkinVertexBase = Entry.SkinVertices.Offset + Sub.BaseVertex;
        Slice.MorphDeltaBase = Entry.MorphDeltas.Offset + Sub.BaseVertex;
        Slice.MorphVertexStride = Entry.Vertices.Count;
        Slice.MorphTargetCount = CpuMesh.HasMorphTargets() ? CpuMesh.Header.MorphTargetCount : 0u;
        Slice.MaterialIndex = Sub.MaterialSlot;
        Slice.VertexFlags = CpuMesh.Header.VertexFlags;
        Slice.LodCount = std::clamp(Sub.LodCount, 1u, 4u);
        for (u32 LodIndex = 0; LodIndex < 4u; ++LodIndex) {
            const u32 SourceLod = std::min(LodIndex, Slice.LodCount - 1u);
            Slice.Lods[LodIndex] = GpuLodDrawRange{
                .FirstIndex = Entry.Indices.Offset + Sub.Lods[SourceLod].FirstIndex,
                .IndexCount = Sub.Lods[SourceLod].IndexCount,
                .SimplifyErrorRelative = Sub.Lods[SourceLod].SimplifyErrorRelative,
                .DeformedVertexCount = Deformable ? CountLodVertices(CpuMesh.Indices, Sub.Lods[SourceLod]) : 0u,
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

[[nodiscard]] const CachedGpuMesh* FindUploadedMesh(
    const std::unordered_map<core::StringId, CachedGpuMesh, core::StringIdHasher>& Meshes,
    core::StringId LogicalPath
) {
    const auto Found = Meshes.find(LogicalPath);
    return Found != Meshes.end() && Found->second.UploadedFrom.IsValid() ? &Found->second : nullptr;
}

}  // namespace

void GpuAssetCache::ImplState::RetireArenaRange(GpuArena& Arena, ArenaRange Range) {
    if (Range.Count > 0) {
        PendingArenaFrees.push_back(
            PendingArenaFree{
                .RetireTimelineValue = Device->GetSafeRetireTimelineValue(),
                .Arena = &Arena,
                .Range = Range,
            }
        );
    }
}

void GpuAssetCache::ImplState::FreeRetiredArenaRanges() {
    if (PendingArenaFrees.empty()) {
        return;
    }
    const u64 CompletedValue = Device->GetCompletedTimelineValue();
    std::erase_if(PendingArenaFrees, [&](const PendingArenaFree& Pending) {
        if (CompletedValue < Pending.RetireTimelineValue) {
            return false;
        }
        Pending.Arena->Free(Pending.Range);
        return true;
    });
}

void GpuAssetCache::ImplState::RetireMeshRanges(const CachedGpuMesh& Mesh) {
    RetireArenaRange(VertexArena, Mesh.Vertices);
    RetireArenaRange(IndexArena, Mesh.Indices);
    RetireArenaRange(ExtraVertexArena, Mesh.ExtraVertices);
    RetireArenaRange(SkinVertexArena, Mesh.SkinVertices);
    RetireArenaRange(MorphDeltaArena, Mesh.MorphDeltas);
    FreeRetiredArenaRanges();
}

std::span<const std::string> GpuAssetCache::FindMeshMorphTargetNames(core::StringId MeshLogicalPath) const noexcept {
    const CachedGpuMesh* Mesh = FindUploadedMesh(Impl->MeshesByPath, MeshLogicalPath);
    return Mesh != nullptr ? std::span<const std::string>(Mesh->MorphTargetNames) : std::span<const std::string>{};
}

std::span<const f32> GpuAssetCache::FindMeshDefaultMorphWeights(core::StringId MeshLogicalPath) const noexcept {
    const CachedGpuMesh* Mesh = FindUploadedMesh(Impl->MeshesByPath, MeshLogicalPath);
    return Mesh != nullptr ? std::span<const f32>(Mesh->DefaultMorphWeights) : std::span<const f32>{};
}

std::optional<u32> GpuAssetCache::ReserveDeformedVertices(u32 VertexCount) {
    if (!IsInitialized()) {
        return std::nullopt;
    }
    ArenaRange& Reserved = Impl->DeformedVertices;
    if (VertexCount > Reserved.Count) {
        const std::optional<ArenaRange> Larger =
            Impl->VertexArena.Allocate(*Impl->Device, VertexCount + VertexCount / 2u);
        if (!Larger.has_value()) {
            PLANA_LOG_ERROR("No room for {} deformed vertices in the vertex buffer", VertexCount);
            return std::nullopt;
        }
        Impl->RetireArenaRange(Impl->VertexArena, Reserved);
        Reserved = *Larger;
    }
    return Reserved.Offset;
}

bool GpuAssetCache::ImplState::UploadCookedMesh(
    CachedGpuMesh& Entry,
    const asset::MeshAssetData& CpuMesh,
    bool ForceImmediate
) {
    using Bytes = std::span<const std::byte>;
    const Bytes Vertices = std::as_bytes(std::span(CpuMesh.Vertices));
    const Bytes Indices = std::as_bytes(std::span(CpuMesh.Indices));
    const Bytes Extra = CpuMesh.HasExtraAttributes() ? std::as_bytes(std::span(CpuMesh.ExtraVertices)) : Bytes{};
    const Bytes Skin = CpuMesh.HasSkinning() ? std::as_bytes(std::span(CpuMesh.SkinVertices)) : Bytes{};
    const Bytes Morph = CpuMesh.HasMorphTargets() ? std::as_bytes(std::span(CpuMesh.MorphDeltas)) : Bytes{};
    const usize TotalBytes = Vertices.size() + Indices.size() + Extra.size() + Skin.size() + Morph.size();
    if (!CanAffordUpload(TotalBytes, ForceImmediate)) {
        return false;
    }

    CachedGpuMesh New{
        .CpuLease = Entry.CpuLease,
        .MaterialSlotPaths = CpuMesh.MaterialSlotPaths,
        .MorphTargetNames = CpuMesh.MorphTargetNames,
        .DefaultMorphWeights = CpuMesh.DefaultMorphWeights,
        .UploadedFrom = Entry.CpuLease.Get(),
        .LastUseMark = Entry.LastUseMark,
    };
    const bool Uploaded = VertexArena.Upload(*Device, Vertices, New.Vertices) &&
        IndexArena.Upload(*Device, Indices, New.Indices) &&
        ExtraVertexArena.Upload(*Device, Extra, New.ExtraVertices) &&
        SkinVertexArena.Upload(*Device, Skin, New.SkinVertices) &&
        MorphDeltaArena.Upload(*Device, Morph, New.MorphDeltas);
    if (!Uploaded) {
        RetireMeshRanges(New);
        return false;
    }
    New.Submeshes = MakeSubmeshDrawSlices(CpuMesh, New);
    RetireMeshRanges(Entry);
    Entry = std::move(New);
    CountUpload(TotalBytes);
    return true;
}

std::span<const GpuSubmeshDrawSlice> GpuAssetCache::ResolveCookedMesh(
    asset::AssetManager& Assets,
    core::StringId MeshLogicalPath,
    core::StringId MaterialOverridePath,
    bool WaitIfLoading
) {
    if (!IsInitialized() || MeshLogicalPath.IsEmpty()) {
        return {};
    }
    CachedGpuMesh& MeshEntry = Impl->MeshesByPath[MeshLogicalPath];
    DrawnMesh& Drawn = MeshEntry.LastDrawn;
    if (Drawn.Frame == Impl->FrameNumber && Drawn.MaterialOverridePath == MaterialOverridePath &&
        (Drawn.Waited || !WaitIfLoading)) {
        return Drawn.Slices;
    }

    PLANA_PROFILE_SCOPE("GpuAssetCache::ResolveCookedMesh");
    MeshEntry.LastUseMark = Impl->UseMark;
    EnsureLoading(Assets, MeshEntry.CpuLease, WaitIfLoading, [&] {
        return WaitIfLoading ? Assets.LoadMeshSync(MeshLogicalPath.GetText())
                             : Assets.LoadMeshAsync(MeshLogicalPath.GetText());
    });

    if (!MeshEntry.UploadedFrom.IsValid() || MeshEntry.UploadedFrom != MeshEntry.CpuLease.Get()) {
        const asset::MeshAssetPtr CpuMesh = Assets.GetMesh(MeshEntry.CpuLease.Get());
        // Until the new asset is up, a swapped mesh keeps drawing its old GPU copy.
        const bool Uploaded = CpuMesh != nullptr && !CpuMesh->Vertices.empty() && !CpuMesh->Indices.empty() &&
            Impl->UploadCookedMesh(MeshEntry, *CpuMesh, WaitIfLoading);
        if (!Uploaded && !MeshEntry.UploadedFrom.IsValid()) {
            return {};
        }
    }

    Drawn = DrawnMesh{
        .Frame = Impl->FrameNumber,
        .MaterialOverridePath = MaterialOverridePath,
        .Waited = WaitIfLoading,
        .Slices = MeshEntry.Submeshes,
    };
    for (GpuSubmeshDrawSlice& Slice : Drawn.Slices) {
        std::string_view TargetMaterialPath = MaterialOverridePath.GetText();
        if (TargetMaterialPath.empty() && Slice.MaterialIndex < MeshEntry.MaterialSlotPaths.size()) {
            TargetMaterialPath = MeshEntry.MaterialSlotPaths[Slice.MaterialIndex];
        }
        Slice.MaterialIndex = Impl->ResolveMaterialIndex(Assets, TargetMaterialPath, WaitIfLoading);
        Slice.DoubleSided = IsMaterialDoubleSided(Slice.MaterialIndex);
        Slice.AlphaBlend = IsMaterialAlphaBlend(Slice.MaterialIndex);
    }
    return Drawn.Slices;
}

}  // namespace plana::render
