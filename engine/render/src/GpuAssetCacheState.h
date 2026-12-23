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
#include "plana/core/Result.h"
#include "plana/render/GpuAssetCache.h"

namespace plana::render {

inline constexpr rhi::BufferUsage VertexArenaUsage = rhi::BufferUsage::Vertex | rhi::BufferUsage::Storage |
    rhi::BufferUsage::ShaderDeviceAddress | rhi::BufferUsage::AccelerationStructureInput;
inline constexpr rhi::BufferUsage IndexArenaUsage = rhi::BufferUsage::Index | rhi::BufferUsage::Storage |
    rhi::BufferUsage::ShaderDeviceAddress | rhi::BufferUsage::AccelerationStructureInput;
inline constexpr rhi::BufferUsage StorageArenaUsage = rhi::BufferUsage::Storage | rhi::BufferUsage::ShaderDeviceAddress;

// A texture that shaders can sample by its bindless index.
struct SampledTexture {
    rhi::TextureHandle Texture{};
    u32 BindlessIndex = rhi::Device::InvalidBindlessIndex;
    bool IsCubemap = false;
};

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

struct CachedGpuMesh {
    asset::MeshLease CpuLease{};
    ArenaRange Vertices;
    ArenaRange Indices;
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
};

// The GPU may still read the range until the device's timeline reaches the value.
struct PendingArenaFree {
    u64 RetireTimelineValue = 0;
    GpuArena* Arena = nullptr;
    ArenaRange Range;
};

struct TransparentStringHash {
    using is_transparent = void;

    [[nodiscard]] usize operator()(std::string_view Text) const noexcept {
        return std::hash<std::string_view>{}(Text);
    }
};

template <typename EntryType>
using EntriesByPath = std::unordered_map<std::string, EntryType, TransparentStringHash, std::equal_to<>>;

// Loads the asset of a cache entry on its first use, and again after it was unloaded.
template <typename LeaseType, typename LoadFunction>
void EnsureLoading(asset::AssetManager& Assets, LeaseType& Lease, bool WaitIfLoading, LoadFunction Load) {
    const asset::AssetLoadState State =
        Lease.IsValid() ? Assets.GetState(Lease.Get()) : asset::AssetLoadState::Unloaded;
    if (State == asset::AssetLoadState::Unloaded) {
        Lease = Load();
    } else if (WaitIfLoading && State == asset::AssetLoadState::Loading) {
        Assets.Wait(Lease.Get());
    }
}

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
    u64 TotalUploadedBytes = 0;
    bool Initialized = false;

    GpuArena VertexArena{ArenaDescription{
        .InitialCapacity = 262144,
        .MinSpareAfterGrowth = 65536,
        .ElementBytes = sizeof(asset::PbrStaticVertex),
        .Usage = VertexArenaUsage,
        .SteadyState = rhi::ResourceState::VertexAndIndexBuffer,
        .DebugName = "GlobalPbrVertexArena",
    }};
    GpuArena IndexArena{ArenaDescription{
        .InitialCapacity = 1048576,
        .MinSpareAfterGrowth = 131072,
        .ElementBytes = sizeof(u32),
        .Usage = IndexArenaUsage,
        .SteadyState = rhi::ResourceState::VertexAndIndexBuffer,
        .DebugName = "GlobalPbrIndexArena",
    }};
    GpuArena ExtraVertexArena{ArenaDescription{
        .InitialCapacity = 65536,
        .MinSpareAfterGrowth = 32768,
        .ElementBytes = sizeof(asset::ExtraMeshVertex),
        .Usage = StorageArenaUsage,
        .SteadyState = rhi::ResourceState::ShaderRead,
        .LimitToStorageRange = true,
        .DebugName = "GlobalExtraVertexArena",
    }};
    GpuArena SkinVertexArena{ArenaDescription{
        .InitialCapacity = 65536,
        .MinSpareAfterGrowth = 32768,
        .ElementBytes = sizeof(asset::SkinnedVertexBinary),
        .Usage = StorageArenaUsage,
        .SteadyState = rhi::ResourceState::ShaderRead,
        .LimitToStorageRange = true,
        .DebugName = "GlobalSkinVertexArena",
    }};
    GpuArena MorphDeltaArena{ArenaDescription{
        .InitialCapacity = 65536,
        .MinSpareAfterGrowth = 32768,
        .ElementBytes = sizeof(asset::MorphDeltaVertexBinary),
        .Usage = StorageArenaUsage,
        .SteadyState = rhi::ResourceState::ShaderRead,
        .LimitToStorageRange = true,
        .DebugName = "GlobalMorphDeltaArena",
    }};
    std::vector<PendingArenaFree> PendingArenaFrees;
    ArenaRange DeformedVertices;
    // Changes when a vertex or index range is given back, because another mesh may get it next.
    u64 GeometryRevision = 0;

    rhi::BufferHandle MaterialBuffer{};
    u32 MaterialBindlessIndex = rhi::Device::InvalidBindlessIndex;

    SampledTexture White;
    SampledTexture Black;
    SampledTexture FlatNormal;
    SampledTexture NeutralOrm;
    SampledTexture Checker;

    std::array<GpuSubmeshDrawSlice, RenderMeshKindCount> ProceduralSlices{};

    // One entry per material index; the shader path is not part of what the GPU reads.
    std::vector<GpuMaterialData> MaterialTable;
    std::vector<std::string> MaterialCustomShaderPaths;
    std::vector<u32> FreeMaterialIndices;
    bool MaterialsDirty = true;
    std::shared_ptr<const MaterialOverrideMap> MaterialOverrides;

    EntriesByPath<CachedGpuTexture> TexturesByPath;
    EntriesByPath<CachedGpuMaterial> MaterialsByPath;
    EntriesByPath<CachedGpuMesh> MeshesByPath;
    u64 UseMark = 0;

    [[nodiscard]] bool CreateMaterialBuffer();
    [[nodiscard]] core::Result<void> CreateBuiltinTextures();
    void AddBuiltinMaterials();
    [[nodiscard]] bool UploadProceduralGeometry();

    void RetireArenaRange(GpuArena& Arena, ArenaRange Range);
    void FreeRetiredArenaRanges();
    void RetireMeshRanges(const CachedGpuMesh& Mesh);
    void RetireMaterial(const CachedGpuMaterial& Material);

    // A frame may always upload one asset, however large. ForceImmediate ignores the budget.
    [[nodiscard]] bool CanAffordUpload(usize Bytes, bool ForceImmediate) const noexcept {
        return ForceImmediate || FrameUploadedBytes == 0 || FrameUploadedBytes + Bytes <= MaxUploadBytesPerFrame;
    }
    void CountUpload(usize Bytes) noexcept {
        FrameUploadedBytes += Bytes;
        TotalUploadedBytes += Bytes;
    }

    // Replaces what the entry had on the GPU. False, with the entry unchanged, when it does not fit now.
    [[nodiscard]] bool UploadCookedMesh(CachedGpuMesh& Entry, const asset::MeshAssetData& CpuMesh, bool ForceImmediate);

    [[nodiscard]] core::Result<SampledTexture> CreateSampledTexture(
        const rhi::TextureDescription& Description,
        std::span<const rhi::TextureUploadSlice> Slices
    );
    void DestroySampledTexture(const SampledTexture& Texture);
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
