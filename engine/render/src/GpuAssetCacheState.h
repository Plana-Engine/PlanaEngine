#pragma once

// GpuAssetCache's private state, shared by its files: GpuAssetCache.cpp (setup, frame bookkeeping, eviction),
// GpuAssetCacheTextures.cpp, GpuAssetCacheMaterials.cpp and GpuAssetCacheMeshes.cpp (upload per asset kind).

#include <array>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "plana/render/GpuAssetCache.h"

namespace plana::render {

// Buffer usages, the arena allocator and the cache entries only GpuAssetCache's files use.
inline constexpr rhi::BufferUsage VertexArenaUsage = rhi::BufferUsage::Vertex | rhi::BufferUsage::Storage |
    rhi::BufferUsage::ShaderDeviceAddress | rhi::BufferUsage::AccelerationStructureInput;
inline constexpr rhi::BufferUsage IndexArenaUsage = rhi::BufferUsage::Index | rhi::BufferUsage::Storage |
    rhi::BufferUsage::ShaderDeviceAddress | rhi::BufferUsage::AccelerationStructureInput;

struct RangeBlock {
    u32 Offset = 0;
    u32 Count = 0;
};

class LinearWithFreeListAllocator {
public:
    void Reset(u32 CapacityElements) {
        Capacity = CapacityElements;
        Used = 0;
        BlockCount = 0;
        LiveAllocations = 0;
    }

    [[nodiscard]] bool Allocate(u32 Count, u32& OutOffset) {
        if (Count == 0) {
            OutOffset = 0;
            return true;
        }
        const usize NeededSlots = LiveAllocations + 2u;
        if (NeededSlots > Blocks.size()) {
            const usize NewCap = std::max({usize{32u}, NeededSlots, Blocks.size() * 2u});
            Blocks.resize(NewCap);
        }

        for (usize Index = 0; Index < BlockCount; ++Index) {
            if (Blocks[Index].Count >= Count) {
                OutOffset = Blocks[Index].Offset;
                if (Blocks[Index].Count == Count) {
                    const usize TailCount = BlockCount - Index - 1u;
                    if (TailCount > 0) {
                        std::memmove(Blocks.data() + Index, Blocks.data() + Index + 1u, TailCount * sizeof(RangeBlock));
                    }
                    --BlockCount;
                } else {
                    Blocks[Index].Offset += Count;
                    Blocks[Index].Count -= Count;
                }
                ++LiveAllocations;
                return true;
            }
        }
        if (static_cast<u64>(Used) + static_cast<u64>(Count) > static_cast<u64>(Capacity)) {
            return false;
        }
        OutOffset = Used;
        Used += Count;
        ++LiveAllocations;
        return true;
    }

    void Free(u32 Offset, u32 Count) noexcept {
        if (Count == 0 || BlockCount >= Blocks.size()) {
            return;
        }
        if (LiveAllocations > 0) {
            --LiveAllocations;
        }

        usize InsertIndex = 0;
        while (InsertIndex < BlockCount && Blocks[InsertIndex].Offset < Offset) {
            ++InsertIndex;
        }
        const usize TailCount = BlockCount - InsertIndex;
        if (TailCount > 0) {
            std::memmove(Blocks.data() + InsertIndex + 1u, Blocks.data() + InsertIndex, TailCount * sizeof(RangeBlock));
        }
        Blocks[InsertIndex] = RangeBlock{.Offset = Offset, .Count = Count};
        ++BlockCount;

        usize WriteIndex = 0;
        for (usize ReadIndex = 1; ReadIndex < BlockCount; ++ReadIndex) {
            RangeBlock& Previous = Blocks[WriteIndex];
            const RangeBlock& Current = Blocks[ReadIndex];
            if (Previous.Offset + Previous.Count >= Current.Offset) {
                const u32 MergedEnd = std::max(Previous.Offset + Previous.Count, Current.Offset + Current.Count);
                Previous.Count = MergedEnd - Previous.Offset;
            } else {
                ++WriteIndex;
                Blocks[WriteIndex] = Current;
            }
        }
        BlockCount = WriteIndex + 1u;

        if (BlockCount > 0) {
            const RangeBlock& Tail = Blocks[BlockCount - 1u];
            if (Tail.Offset + Tail.Count == Used) {
                Used = Tail.Offset;
                --BlockCount;
            }
        }
    }

    void GrowCapacity(u32 NewCapacity) noexcept {
        Capacity = std::max(Capacity, NewCapacity);
    }

    [[nodiscard]] u32 GetCapacity() const noexcept {
        return Capacity;
    }
    [[nodiscard]] u32 GetHighWaterMark() const noexcept {
        return Used;
    }

private:
    u32 Capacity = 0;
    u32 Used = 0;
    usize LiveAllocations = 0;
    usize BlockCount = 0;
    std::vector<RangeBlock> Blocks;
};

struct CachedGpuTexture {
    asset::TextureLease CpuLease{};
    rhi::TextureHandle GpuTexture{};
    u32 BindlessIndex = rhi::Device::InvalidBindlessIndex;
    bool IsCubemap = false;
    bool Uploaded = false;
    u64 LastUseMark = 0;
    bool FailureLogged = false;
};

struct DeferredArenaFreeEntry {
    u64 RetireTimelineValue = 0;
    u32 VertexOffset = 0;
    u32 VertexCount = 0;
    u32 IndexOffset = 0;
    u32 IndexCount = 0;
    u32 ExtraOffset = 0;
    u32 ExtraCount = 0;
    u32 SkinOffset = 0;
    u32 SkinCount = 0;
    u32 MorphOffset = 0;
    u32 MorphCount = 0;
};

struct CachedGpuMaterial {
    asset::MaterialLease CpuLease{};
    u32 MaterialSlotIndex = 0;
    std::string AlbedoPath;
    std::string NormalPath;
    std::string OrmPath;
    std::string EmissivePath;
    std::string CustomPath;
    std::string RampPath;
    std::string FaceSdfPath;
    std::string MatCapPath;
    std::string DetailNormalPath;
    std::string ToonControlPath;
    std::string CustomShaderPath;
    bool FullyResolved = false;
    u64 LastUseMark = 0;
};

struct TransparentStringHash {
    using is_transparent = void;

    [[nodiscard]] usize operator()(std::string_view Text) const noexcept {
        return std::hash<std::string_view>{}(Text);
    }
    [[nodiscard]] usize operator()(const std::string& Text) const noexcept {
        return std::hash<std::string_view>{}(Text);
    }
    [[nodiscard]] usize operator()(const char* Text) const noexcept {
        return std::hash<std::string_view>{}(Text);
    }
};

struct CachedGpuMesh {
    asset::MeshLease CpuLease{};
    u32 VertexOffset = 0;
    u32 VertexCount = 0;
    u32 ExtraOffset = 0;
    u32 ExtraCount = 0;
    u32 SkinOffset = 0;
    u32 SkinCount = 0;
    u32 MorphOffset = 0;
    u32 MorphCount = 0;
    u32 IndexOffset = 0;
    u32 IndexCount = 0;
    std::vector<GpuSubmeshDrawSlice> Submeshes;
    std::vector<std::string> MaterialSlotPaths;
    std::vector<std::string> MorphTargetNames;
    std::vector<f32> DefaultMorphWeights;
    bool Uploaded = false;
    u64 LastUseMark = 0;
};

// How a geometry arena's GPU buffer grows when an allocation does not fit.
struct ArenaGrowth {
    u32 MinSlack = 0;
    usize ElementBytes = 0;
    bool IsStorageBuffer = false;
    rhi::BufferUsage Usage{};
    rhi::ResourceState SteadyState{};
    const char* DebugName = "";
};

struct GpuAssetCache::ImplState {
    static constexpr u32 InitialMaxVertices = 262144;
    static constexpr u32 InitialMaxExtraVertices = 65536;
    static constexpr u32 InitialMaxSkinVertices = 65536;
    static constexpr u32 InitialMaxMorphDeltas = 65536;
    static constexpr u32 InitialMaxIndices = 1048576;
    static constexpr u32 MaxMaterials = 2048;

    rhi::Device* Device = nullptr;
    rhi::SamplerHandle MaterialSampler{};
    usize MaxUploadBytesPerFrame = 16ULL * 1024ULL * 1024ULL;
    usize FrameUploadedBytes = 0;
    usize LastFrameUploadedBytes = 0;
    u64 TotalUploadedBytes = 0;
    bool Initialized = false;

    rhi::BufferHandle VertexBuffer{};
    rhi::BufferHandle ExtraVertexBuffer{};
    rhi::BufferHandle SkinVertexBuffer{};
    rhi::BufferHandle MorphDeltaBuffer{};
    rhi::BufferHandle IndexBuffer{};
    rhi::BufferHandle MaterialBuffer{};
    u32 VertexBindlessIndex = rhi::Device::InvalidBindlessIndex;
    u32 IndexBindlessIndex = rhi::Device::InvalidBindlessIndex;
    u32 ExtraVertexBindlessIndex = rhi::Device::InvalidBindlessIndex;
    u64 GeometryRevision = 0;
    u32 SkinVertexBindlessIndex = rhi::Device::InvalidBindlessIndex;
    u32 MorphDeltaBindlessIndex = rhi::Device::InvalidBindlessIndex;
    u32 MaterialBindlessIndex = rhi::Device::InvalidBindlessIndex;

    LinearWithFreeListAllocator VertexArena;
    LinearWithFreeListAllocator ExtraArena;
    LinearWithFreeListAllocator SkinArena;
    LinearWithFreeListAllocator MorphArena;
    LinearWithFreeListAllocator IndexArena;

    rhi::TextureHandle DefaultWhiteTexture{};
    rhi::TextureHandle DefaultBlackTexture{};
    rhi::TextureHandle DefaultFlatNormalTexture{};
    rhi::TextureHandle DefaultOrmTexture{};
    rhi::TextureHandle CheckerTexture{};
    u32 DefaultWhiteBindless = rhi::Device::InvalidBindlessIndex;
    u32 DefaultBlackBindless = rhi::Device::InvalidBindlessIndex;
    u32 DefaultFlatNormalBindless = rhi::Device::InvalidBindlessIndex;
    u32 DefaultOrmBindless = rhi::Device::InvalidBindlessIndex;
    u32 CheckerBindless = rhi::Device::InvalidBindlessIndex;

    std::array<GpuSubmeshDrawSlice, RenderMeshKindCount> ProceduralSlices{};
    u32 DefaultSolidMaterialIndex = 0;
    u32 DefaultCheckerMaterialIndex = 1;
    u32 DefaultGridMaterialIndex = 2;
    // Slots [0, BuiltinMaterialCount) hold the built-in materials above and are never retired.
    static constexpr u32 BuiltinMaterialCount = 3;

    std::vector<GpuMaterialData> MaterialCpuTable;
    std::vector<std::string> MaterialCustomShaderPaths;
    std::vector<u32> FreeMaterialSlots;
    bool MaterialsDirty = true;

    std::unordered_map<std::string, CachedGpuTexture, TransparentStringHash, std::equal_to<>> TexturesByPath;
    std::unordered_map<std::string, CachedGpuMaterial, TransparentStringHash, std::equal_to<>> MaterialsByPath;
    std::shared_ptr<const MaterialOverrideMap> MaterialOverrides;
    std::unordered_map<std::string, CachedGpuMesh, TransparentStringHash, std::equal_to<>> MeshesByPath;
    std::vector<DeferredArenaFreeEntry> PendingArenaFrees;
    u64 UseMark = 0;

    [[nodiscard]] bool ComputeGrownArenaCapacity(
        u32 CurrentCap,
        u32 UsedCount,
        u32 NeedCount,
        u32 MinSlack,
        usize ElementBytes,
        bool IsStorageBuffer,
        u32& OutNewCap
    ) const noexcept;

    // Initialize's steps, in order.
    [[nodiscard]] bool CreateArenaBuffers();
    [[nodiscard]] bool CreateDefaultTextures();
    void ResetBuiltinMaterials();
    [[nodiscard]] bool UploadProceduralGeometry();

    void RetireMeshRanges(const CachedGpuMesh& Mesh);

    void RetireMaterialSlot(const CachedGpuMaterial& Material);

    void RetireTextureResources(const CachedGpuTexture& Texture);

    template <typename MeshPredicate, typename MaterialPredicate, typename TexturePredicate>
    u32 RetireWhere(MeshPredicate RetireMesh, MaterialPredicate RetireMaterial, TexturePredicate RetireTexture);

    void DrainCompletedArenaFrees();

    [[nodiscard]] bool CanAffordUpload(usize Bytes, bool ForceImmediate) const noexcept {
        if (ForceImmediate || FrameUploadedBytes == 0) {
            return true;
        }
        return (FrameUploadedBytes + Bytes) <= MaxUploadBytesPerFrame;
    }

    [[nodiscard]] bool GrowArenaBuffer(
        rhi::BufferHandle& Handle,
        u32 OldUsedCount,
        u32 NewCapacityCount,
        usize ElementBytes,
        rhi::BufferUsage Usage,
        rhi::ResourceState SteadyState,
        const char* DebugName,
        u32* OptionalBindlessSlot
    );

    // Allocates Count elements in Arena, growing Buffer when the arena is full.
    [[nodiscard]] bool AllocateGrowing(
        LinearWithFreeListAllocator& Arena,
        rhi::BufferHandle& Buffer,
        u32* BindlessSlot,
        const ArenaGrowth& Growth,
        u32 Count,
        u32& OutOffset
    );

    // Copies a loaded mesh into the arenas and fills MeshEntry; false (nothing kept) when the frame's upload budget
    // or an arena runs out.
    [[nodiscard]] bool UploadCookedMesh(
        CachedGpuMesh& MeshEntry,
        const asset::MeshAssetData& CpuMesh,
        bool ForceImmediate
    );

    static void LogTextureFallback(CachedGpuTexture& Entry, std::string_view Path, std::string_view Reason);

    u32 ResolveTextureBindless(
        asset::AssetManager& Assets,
        std::string_view LogicalPath,
        u32 FallbackBindless,
        bool WaitIfLoading
    );

    u32 ResolveMaterialIndex(asset::AssetManager& Assets, std::string_view MaterialPath, bool WaitIfLoading);
};

}  // namespace plana::render
