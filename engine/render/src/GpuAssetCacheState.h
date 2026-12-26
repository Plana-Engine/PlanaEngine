#pragma once

#include <array>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "../shaders/GpuTypes.slang"
#include "GpuArena.h"
#include "SampledTexture.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/TransparentStringHash.h"
#include "plana/render/GpuAssetCache.h"

namespace plana::render {

inline constexpr rhi::BufferUsage VertexArenaUsage = rhi::BufferUsage::Vertex | rhi::BufferUsage::Storage |
    rhi::BufferUsage::ShaderDeviceAddress | rhi::BufferUsage::AccelerationStructureInput;
inline constexpr rhi::BufferUsage IndexArenaUsage = rhi::BufferUsage::Index | rhi::BufferUsage::Storage |
    rhi::BufferUsage::ShaderDeviceAddress | rhi::BufferUsage::AccelerationStructureInput;
inline constexpr rhi::BufferUsage StorageArenaUsage = rhi::BufferUsage::Storage | rhi::BufferUsage::ShaderDeviceAddress;

struct CachedGpuTexture {
    asset::TextureLease CpuLease{};
    SampledTexture Gpu{};
    // The CPU asset the GPU copy came from; another one in CpuLease means the asset was swapped.
    asset::TextureAssetHandle UploadedFrom{};
    u64 LastUseMark = 0;
    bool FailureLogged = false;
};

struct CachedGpuMaterial {
    asset::MaterialLease CpuLease{};
    u32 TableIndex = 0;
    // The CPU asset the table entry was last made from. Null while it loads.
    asset::MaterialAssetPtr Source;
    u64 LastUseMark = 0;
};

// The submeshes with their materials, as resolved in Frame. Further objects of that frame draw them as they are.
struct DrawnMesh {
    u64 Frame = 0;
    core::StringId MaterialOverridePath;
    MeshWinding Winding = MeshWinding::AsCooked;
    bool Waited = false;
    std::vector<GpuSubmeshDrawSlice> Slices;
};

struct CachedGpuMesh {
    asset::MeshLease CpuLease{};
    ArenaRange Vertices;
    ArenaRange Indices;
    // The same triangles the other way round. Empty until something mirrored draws the mesh.
    ArenaRange ReversedIndices;
    ArenaRange ExtraVertices;
    ArenaRange SkinVertices;
    ArenaRange MorphDeltas;
    std::vector<GpuSubmeshDrawSlice> Submeshes;
    std::vector<std::string> MaterialSlotPaths;
    std::vector<std::string> MorphTargetNames;
    std::vector<f32> DefaultMorphWeights;
    // The CPU asset the GPU copy came from; another one in CpuLease means the asset was swapped.
    asset::MeshAssetHandle UploadedFrom{};
    u64 LastUseMark = 0;
    DrawnMesh LastDrawn;
};

[[nodiscard]] std::vector<u32> ReverseTriangles(std::span<const u32> Indices);

struct CachedMeshCopies {
    std::shared_ptr<const RenderMeshCopies> Source;
    ArenaRange Range;
};

// Points a slice of the range From at the same place in the range To.
void MoveIndices(GpuSubmeshDrawSlice& Slice, ArenaRange From, ArenaRange To) noexcept;

// The GPU may still read the range until the device's timeline reaches the value.
struct PendingArenaFree {
    u64 RetireTimelineValue = 0;
    GpuArena* Arena = nullptr;
    ArenaRange Range;
};

template <typename EntryType>
using EntriesByPath = std::unordered_map<std::string, EntryType, core::TransparentStringHash, std::equal_to<>>;

struct GpuAssetCache::ImplState {
    static constexpr u32 MaxMaterials = 2048;
    static constexpr u32 SolidMaterialIndex = 0;
    static constexpr u32 CheckerMaterialIndex = 1;
    static constexpr u32 GridMaterialIndex = 2;
    static constexpr u32 BuiltinMaterialCount = 3;

    rhi::Device* Device = nullptr;
    rhi::SamplerHandle MaterialSampler{};
    usize MaxUploadBytesPerFrame = 0;
    usize FrameUploadedBytes = 0;
    usize LastFrameUploadedBytes = 0;
    bool AssetsLeft = false;  // of those resolved since BeginFrameUploads: still loading, or over the upload budget
    u64 TotalUploadedBytes = 0;
    u64 ContentRevision = 0;
    bool Initialized = false;

    GpuArena VertexArena{ArenaDescription{
        .InitialCapacity = 262144,
        .MinSpareAfterGrowth = 65536,
        .ElementBytes = sizeof(asset::PbrStaticVertex),
        .Usage = VertexArenaUsage,
        .DebugName = "GlobalPbrVertexArena",
    }};
    GpuArena IndexArena{ArenaDescription{
        .InitialCapacity = 1048576,
        .MinSpareAfterGrowth = 131072,
        .ElementBytes = sizeof(u32),
        .Usage = IndexArenaUsage,
        .DebugName = "GlobalPbrIndexArena",
    }};
    GpuArena ExtraVertexArena{ArenaDescription{
        .InitialCapacity = 65536,
        .MinSpareAfterGrowth = 32768,
        .ElementBytes = sizeof(asset::ExtraMeshVertex),
        .Usage = StorageArenaUsage,
        .LimitToStorageRange = true,
        .DebugName = "GlobalExtraVertexArena",
    }};
    GpuArena SkinVertexArena{ArenaDescription{
        .InitialCapacity = 65536,
        .MinSpareAfterGrowth = 32768,
        .ElementBytes = sizeof(asset::SkinnedVertexBinary),
        .Usage = StorageArenaUsage,
        .LimitToStorageRange = true,
        .DebugName = "GlobalSkinVertexArena",
    }};
    GpuArena MorphDeltaArena{ArenaDescription{
        .InitialCapacity = 65536,
        .MinSpareAfterGrowth = 32768,
        .ElementBytes = sizeof(asset::MorphDeltaVertexBinary),
        .Usage = StorageArenaUsage,
        .LimitToStorageRange = true,
        .DebugName = "GlobalMorphDeltaArena",
    }};
    GpuArena MeshCopyArena{ArenaDescription{
        .InitialCapacity = 1024,
        .MinSpareAfterGrowth = 32768,
        .ElementBytes = sizeof(GpuMeshCopy),
        .Usage = StorageArenaUsage,
        .LimitToStorageRange = true,
        .DebugName = "GlobalMeshCopyArena",
    }};
    std::vector<CachedMeshCopies> MeshCopies;
    std::vector<PendingArenaFree> PendingArenaFrees;
    ArenaRange DeformedVertices;
    // Changes when a vertex or index range is given back, because another mesh may get it next.

    GraphBuffer MaterialBuffer;

    SampledTexture White;
    SampledTexture Black;
    SampledTexture FlatNormal;
    SampledTexture NeutralOrm;
    SampledTexture Checker;

    std::array<GpuSubmeshDrawSlice, RenderMeshKindCount> ProceduralSlices{};
    ArenaRange ProceduralIndices;
    ArenaRange ReversedProceduralIndices;

    // One entry per material index; the shader path is not part of what the GPU reads.
    std::vector<GpuMaterialData> MaterialTable;
    std::vector<std::string> MaterialCustomShaderPaths;
    std::vector<u32> FreeMaterialIndices;
    bool MaterialsDirty = true;
    std::shared_ptr<const MaterialOverrideMap> MaterialOverrides;

    EntriesByPath<CachedGpuTexture> TexturesByPath;
    EntriesByPath<CachedGpuMaterial> MaterialsByPath;
    std::unordered_map<core::StringId, CachedGpuMesh, core::StringIdHasher> MeshesByPath;
    u64 UseMark = 0;
    u64 FrameNumber = 1;

    [[nodiscard]] bool CreateMaterialBuffer();
    [[nodiscard]] core::Result<void> CreateBuiltinTextures();
    void AddBuiltinMaterials();
    [[nodiscard]] bool UploadProceduralGeometry();

    void RetireArenaRange(GpuArena& Arena, ArenaRange Range);
    void RetireUnheldMeshCopies();
    void FreeRetiredArenaRanges();
    void RetireMeshRanges(const CachedGpuMesh& Mesh);
    void RetireMaterial(const CachedGpuMaterial& Material);

    // Loads the asset of a cache entry on its first use, and again after it was unloaded.
    template <typename LeaseType, typename LoadFunction>
    void EnsureLoading(asset::AssetManager& Assets, LeaseType& Lease, bool WaitIfLoading, LoadFunction Load) {
        const auto GetState = [&] {
            return Lease.HoldsSlot() ? Assets.GetState(Lease.Get()) : asset::AssetLoadState::Unloaded;
        };
        if (GetState() == asset::AssetLoadState::Unloaded) {
            Lease = Load();
        } else if (WaitIfLoading && GetState() == asset::AssetLoadState::Loading) {
            Assets.Wait(Lease.Get());
        }
        AssetsLeft = AssetsLeft || GetState() == asset::AssetLoadState::Loading;
    }

    // A frame may always upload one asset, however large. ForceImmediate ignores the budget.
    [[nodiscard]] bool CanAffordUpload(usize Bytes, bool ForceImmediate) noexcept {
        const bool Affordable =
            ForceImmediate || FrameUploadedBytes == 0 || FrameUploadedBytes + Bytes <= MaxUploadBytesPerFrame;
        AssetsLeft = AssetsLeft || !Affordable;
        return Affordable;
    }
    void CountUpload(usize Bytes) noexcept {
        FrameUploadedBytes += Bytes;
        TotalUploadedBytes += Bytes;
        ++ContentRevision;
    }

    // Replaces what the entry had on the GPU. False, with the entry unchanged, when it does not fit now.
    [[nodiscard]] bool UploadCookedMesh(CachedGpuMesh& Entry, const asset::MeshAssetData& CpuMesh, bool ForceImmediate);

    // False when it does not fit now.
    [[nodiscard]] bool UploadReversedIndices(
        CachedGpuMesh& Entry,
        const asset::MeshAssetData& CpuMesh,
        bool ForceImmediate
    );

    u32 ResolveTextureBindless(
        asset::AssetManager& Assets,
        std::string_view LogicalPath,
        u32 FallbackBindless,
        bool WaitIfLoading
    );

    // Null when the material table is full.
    [[nodiscard]] CachedGpuMaterial* FindOrAddMaterial(std::string_view MaterialPath);
    [[nodiscard]] GpuMaterialData MakeGpuMaterial(
        asset::AssetManager& Assets,
        const asset::MaterialAssetData& CpuMaterial,
        const asset::MaterialBinaryDescription& Description,
        bool WaitIfLoading
    );
    [[nodiscard]] u32 ResolveMaterialIndex(
        asset::AssetManager& Assets,
        std::string_view MaterialPath,
        bool WaitIfLoading
    );
};

}  // namespace plana::render
