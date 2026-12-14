#include "plana/render/GpuAssetCache.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/core/ScopeExit.h"
#include "plana/render/ProceduralGeometry.h"
#include "plana/render/ShaderInterop.h"

namespace plana::render {

namespace {

// The vertex and index arenas: drawn from, read by shaders that fetch the triangle a ray hit, and ray tracing build
// input.
constexpr rhi::BufferUsage VertexArenaUsage = rhi::BufferUsage::Vertex | rhi::BufferUsage::Storage |
    rhi::BufferUsage::ShaderDeviceAddress | rhi::BufferUsage::AccelerationStructureInput;
constexpr rhi::BufferUsage IndexArenaUsage = rhi::BufferUsage::Index | rhi::BufferUsage::Storage |
    rhi::BufferUsage::ShaderDeviceAddress | rhi::BufferUsage::AccelerationStructureInput;

rhi::Format ToRhiTextureFormat(asset::CookedPixelFormat PixelFormat) noexcept {
    switch (PixelFormat) {
        case asset::CookedPixelFormat::RGBA8Unorm:
            return rhi::Format::RGBA8Unorm;
        case asset::CookedPixelFormat::RGBA8Srgb:
            return rhi::Format::RGBA8Srgb;
        case asset::CookedPixelFormat::RG16Float:
            return rhi::Format::RG16Float;
        case asset::CookedPixelFormat::RGBA16Float:
            return rhi::Format::RGBA16Float;
        case asset::CookedPixelFormat::RGBA32Float:
            return rhi::Format::RGBA32Float;
        case asset::CookedPixelFormat::Undefined:
        case asset::CookedPixelFormat::BC1Unorm:
        case asset::CookedPixelFormat::BC1Srgb:
        case asset::CookedPixelFormat::BC3Unorm:
        case asset::CookedPixelFormat::BC3Srgb:
        case asset::CookedPixelFormat::BC5Unorm:
        case asset::CookedPixelFormat::BC7Unorm:
        case asset::CookedPixelFormat::BC7Srgb:
            // Block-compressed formats are reserved in the cooked format but not uploaded yet.
            break;
    }
    return rhi::Format::Undefined;
}

constexpr u32 CheckerTextureDimension = 512;
constexpr u32 CheckerSquaresPerUv = 8;

f32 SrgbToLinear(u8 Value) noexcept {
    const f32 C = static_cast<f32>(Value) / 255.0f;
    return C <= 0.04045f ? C / 12.92f : std::pow((C + 0.055f) / 1.055f, 2.4f);
}

u8 LinearToSrgb(f32 Linear) noexcept {
    const f32 L = std::clamp(Linear, 0.0f, 1.0f);
    const f32 C = L <= 0.0031308f ? L * 12.92f : 1.055f * std::pow(L, 1.0f / 2.4f) - 0.055f;
    return static_cast<u8>(std::lround(C * 255.0f));
}

// Gray checker (sRGB 245 / 172) with every mip down to 1x1, box-filtered in linear space.
std::vector<std::vector<u8>> BuildCheckerMipChain() {
    constexpr u32 SquareTexels = CheckerTextureDimension / CheckerSquaresPerUv;
    std::vector<f32> Linear(static_cast<usize>(CheckerTextureDimension) * CheckerTextureDimension);
    for (u32 Py = 0; Py < CheckerTextureDimension; ++Py) {
        for (u32 Px = 0; Px < CheckerTextureDimension; ++Px) {
            const bool Bright = (((Px / SquareTexels) + (Py / SquareTexels)) % 2u) == 0u;
            Linear[static_cast<usize>(Py) * CheckerTextureDimension + Px] = SrgbToLinear(Bright ? 245u : 172u);
        }
    }

    std::vector<std::vector<u8>> Mips;
    u32 Dimension = CheckerTextureDimension;
    while (true) {
        std::vector<u8>& Pixels = Mips.emplace_back(static_cast<usize>(Dimension) * Dimension * 4u, 255u);
        for (usize Index = 0; Index < Linear.size(); ++Index) {
            const u8 Value = LinearToSrgb(Linear[Index]);
            Pixels[Index * 4u + 0u] = Value;
            Pixels[Index * 4u + 1u] = Value;
            Pixels[Index * 4u + 2u] = Value;
        }
        if (Dimension == 1u) {
            break;
        }
        const u32 Half = Dimension / 2u;
        std::vector<f32> Next(static_cast<usize>(Half) * Half);
        for (u32 Py = 0; Py < Half; ++Py) {
            for (u32 Px = 0; Px < Half; ++Px) {
                const usize Source = static_cast<usize>(Py) * 2u * Dimension + static_cast<usize>(Px) * 2u;
                Next[static_cast<usize>(Py) * Half + Px] = 0.25f *
                    (Linear[Source] + Linear[Source + 1u] + Linear[Source + Dimension] +
                     Linear[Source + Dimension + 1u]);
            }
        }
        Linear = std::move(Next);
        Dimension = Half;
    }
    return Mips;
}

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

    bool Allocate(u32 Count, u32& OutOffset) {
        if (Count == 0) {
            OutOffset = 0;
            return true;
        }
        // Pre-reserve free-list slot capacity upfront so Free() is strictly allocation-free and
        // noexcept.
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

        // Coalesce adjacent or overlapping free blocks in-place.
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

        // Reclaim tail block back into linear high-water mark when possible.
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
    // GpuAssetCache::ImplState::UseMark of the last resolve that touched it.
    u64 LastUseMark = 0;
    // Set once the upload failed for a reason that will not go away (logged once, the fallback is used).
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

}  // namespace

core::Vec4 ComputeDielectricSpecular(const asset::MaterialBinaryDescription& Description) noexcept {
    // KHR_materials_ior: IOR 0 means infinite (F0 = 1, the specular-glossiness compatibility mode); other values
    // below 1 are invalid and clamp to 1.
    f32 F0FromIor = 1.0f;
    if (Description.Ior != 0.0f) {
        const f32 Ior = std::max(Description.Ior, 1.0f);
        const f32 Ratio = (Ior - 1.0f) / (Ior + 1.0f);
        F0FromIor = Ratio * Ratio;
    }
    const f32 SpecularFactor = std::clamp(Description.SpecularFactor, 0.0f, 1.0f);
    const auto Channel = [&](f32 Color) {
        return std::min(F0FromIor * std::max(Color, 0.0f), 1.0f) * SpecularFactor;
    };
    return core::Vec4{
        Channel(Description.SpecularColorFactor[0]),
        Channel(Description.SpecularColorFactor[1]),
        Channel(Description.SpecularColorFactor[2]),
        SpecularFactor,
    };
}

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
    // Bumped whenever freed mesh geometry returns to the vertex or index arena (its range may hold another mesh
    // later).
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

    std::vector<GpuMaterialData> MaterialCpuTable;
    std::vector<u32> FreeMaterialSlots;
    bool MaterialsDirty = true;

    std::unordered_map<std::string, CachedGpuTexture, TransparentStringHash, std::equal_to<>> TexturesByPath;
    std::unordered_map<std::string, CachedGpuMaterial, TransparentStringHash, std::equal_to<>> MaterialsByPath;
    // Live material look overrides (RenderScene::MaterialOverrides); ResolveMaterialIndex prefers them.
    std::shared_ptr<const MaterialOverrideMap> MaterialOverrides;
    std::unordered_map<std::string, CachedGpuMesh, TransparentStringHash, std::equal_to<>> MeshesByPath;
    std::vector<DeferredArenaFreeEntry> PendingArenaFrees;
    // Raised by MarkAllUnused; every resolve stamps the entries it touches with it.
    u64 UseMark = 0;

    [[nodiscard]] bool ComputeGrownArenaCapacity(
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

    // Frees the arena ranges of an uploaded mesh once the GPU finished the frames that may still draw it.
    void RetireMeshRanges(const CachedGpuMesh& Mesh) {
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

    void RetireMaterialSlot(const CachedGpuMaterial& Material) {
        const u32 SlotIndex = Material.MaterialSlotIndex;
        if (SlotIndex >= 2u && SlotIndex < MaterialCpuTable.size()) {
            MaterialCpuTable[SlotIndex] = MaterialCpuTable[0];
            FreeMaterialSlots.push_back(SlotIndex);
            MaterialsDirty = true;
        }
    }

    void RetireTextureResources(const CachedGpuTexture& Texture) {
        if (Texture.BindlessIndex != rhi::Device::InvalidBindlessIndex) {
            if (Texture.IsCubemap) {
                Device->UnregisterBindlessCubemap(Texture.BindlessIndex);
            } else {
                Device->UnregisterBindlessTexture(Texture.BindlessIndex);
            }
        }
        if (Texture.GpuTexture.IsValid()) {
            Device->DestroyTexture(Texture.GpuTexture);
        }
    }

    // Drops every cached mesh, material and texture the predicates pick: frees its GPU memory and slots and
    // releases its asset lease. Returns how many were dropped.
    template <typename MeshPredicate, typename MaterialPredicate, typename TexturePredicate>
    u32 RetireWhere(MeshPredicate RetireMesh, MaterialPredicate RetireMaterial, TexturePredicate RetireTexture) {
        u32 Retired = 0;
        Retired += static_cast<u32>(std::erase_if(MeshesByPath, [&](const auto& Entry) {
            if (!RetireMesh(Entry.second)) {
                return false;
            }
            RetireMeshRanges(Entry.second);
            return true;
        }));
        Retired += static_cast<u32>(std::erase_if(MaterialsByPath, [&](const auto& Entry) {
            if (!RetireMaterial(Entry.second)) {
                return false;
            }
            RetireMaterialSlot(Entry.second);
            return true;
        }));
        Retired += static_cast<u32>(std::erase_if(TexturesByPath, [&](const auto& Entry) {
            if (!RetireTexture(Entry.second)) {
                return false;
            }
            RetireTextureResources(Entry.second);
            return true;
        }));
        return Retired;
    }

    void DrainCompletedArenaFrees() {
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

    [[nodiscard]] bool CanAffordUpload(usize Bytes, bool ForceImmediate) const noexcept {
        if (ForceImmediate || FrameUploadedBytes == 0) {
            return true;
        }
        return (FrameUploadedBytes + Bytes) <= MaxUploadBytesPerFrame;
    }

    bool GrowArenaBuffer(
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

    // Logs why a texture uses the fallback instead of its own pixels, once per texture.
    static void LogTextureFallback(CachedGpuTexture& Entry, std::string_view Path, std::string_view Reason) {
        if (!Entry.FailureLogged) {
            Entry.FailureLogged = true;
            PLANA_LOG_WARN(Render, "Texture '{}' uses the fallback texture: {}", Path, Reason);
        }
    }

    u32 ResolveTextureBindless(
        asset::AssetManager& Assets,
        std::string_view LogicalPath,
        u32 FallbackBindless,
        bool WaitIfLoading
    ) {
        if (LogicalPath.empty()) {
            return FallbackBindless;
        }

        const std::string Key(LogicalPath);
        auto& Entry = TexturesByPath[Key];
        Entry.LastUseMark = UseMark;
        if (!Entry.CpuLease.IsValid() || Assets.GetTextureState(Entry.CpuLease) == asset::AssetLoadState::Unloaded) {
            Entry.CpuLease = WaitIfLoading ? Assets.LoadTextureSync(Key) : Assets.LoadTextureAsync(Key);
        } else if (WaitIfLoading && Assets.GetTextureState(Entry.CpuLease) == asset::AssetLoadState::Loading) {
            Assets.WaitAllPending();
        }

        if (Entry.Uploaded && Entry.BindlessIndex != rhi::Device::InvalidBindlessIndex) {
            return Entry.BindlessIndex;
        }

        const asset::TextureAssetPtr CpuTexture = Assets.GetTexture(Entry.CpuLease);
        if (!CpuTexture || CpuTexture->Mips.empty()) {
            return FallbackBindless;
        }

        usize TotalBytes = 0;
        for (const asset::TextureMipPayload& Mip : CpuTexture->Mips) {
            TotalBytes += Mip.Pixels.size();
        }
        if (!CanAffordUpload(TotalBytes, WaitIfLoading)) {
            return FallbackBindless;
        }
        const rhi::Format GpuFormat = ToRhiTextureFormat(CpuTexture->Header.PixelFormat);
        if (GpuFormat == rhi::Format::Undefined) {
            LogTextureFallback(Entry, Key, "its pixel format cannot be uploaded");
            return FallbackBindless;
        }

        const rhi::TextureHandle GpuTexture = Device->CreateTexture(
            rhi::TextureDescription{
                .Width = CpuTexture->Header.Width,
                .Height = CpuTexture->Header.Height,
                .MipLevels = CpuTexture->Header.MipLevels,
                .ArrayLayers = std::max(1u, CpuTexture->Header.ArrayLayers),
                .Dimension = CpuTexture->Header.IsCubemap != 0 ? rhi::TextureDimension::TextureCube
                                                               : rhi::TextureDimension::Texture2D,
                .PixelFormat = GpuFormat,
                .Usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDestination,
                .DebugName = Key,
            }
        );
        if (!GpuTexture.IsValid()) {
            LogTextureFallback(Entry, Key, "creating the GPU texture failed");
            return FallbackBindless;
        }

        std::vector<rhi::TextureUploadSlice> Slices;
        Slices.reserve(CpuTexture->Mips.size());
        for (const asset::TextureMipPayload& Mip : CpuTexture->Mips) {
            Slices.push_back(
                rhi::TextureUploadSlice{
                    .MipLevel = Mip.MipLevel,
                    .ArrayLayer = Mip.ArrayLayer,
                    .Pixels = Mip.Pixels.data(),
                    .SizeBytes = Mip.Pixels.size(),
                }
            );
        }

        if (!Device->UploadTextureSubresources(GpuTexture, Slices, rhi::ResourceState::ShaderRead)) {
            Device->DestroyTexture(GpuTexture);
            LogTextureFallback(Entry, Key, "uploading its mips failed (size does not match the format?)");
            return FallbackBindless;
        }

        const bool IsCube = (CpuTexture->Header.IsCubemap != 0);
        const u32 BoundSlot = IsCube ? Device->RegisterBindlessCubemap(GpuTexture, MaterialSampler)
                                     : Device->RegisterBindlessTexture(GpuTexture, MaterialSampler);
        if (BoundSlot == rhi::Device::InvalidBindlessIndex) {
            Device->DestroyTexture(GpuTexture);
            LogTextureFallback(Entry, Key, "no free bindless texture slot");
            return FallbackBindless;
        }

        Entry.GpuTexture = GpuTexture;
        Entry.IsCubemap = IsCube;
        Entry.BindlessIndex = BoundSlot;
        Entry.Uploaded = true;
        FrameUploadedBytes += TotalBytes;
        TotalUploadedBytes += TotalBytes;
        return Entry.BindlessIndex;
    }

    u32 ResolveMaterialIndex(asset::AssetManager& Assets, std::string_view MaterialPath, bool WaitIfLoading) {
        if (MaterialPath.empty()) {
            return DefaultSolidMaterialIndex;
        }
        if (MaterialPath == BuiltinCheckerMaterialPath) {
            return DefaultCheckerMaterialIndex;
        }

        const std::string Key(MaterialPath);
        auto It = MaterialsByPath.find(Key);
        if (It == MaterialsByPath.end()) {
            if (FreeMaterialSlots.empty() && MaterialCpuTable.size() >= MaxMaterials) {
                return DefaultSolidMaterialIndex;
            }
            CachedGpuMaterial NewMaterial{};
            NewMaterial.CpuLease = WaitIfLoading ? Assets.LoadMaterialSync(Key) : Assets.LoadMaterialAsync(Key);

            GpuMaterialData Placeholder{};
            Placeholder.AlbedoBindlessIndex = DefaultWhiteBindless;
            Placeholder.NormalBindlessIndex = DefaultFlatNormalBindless;
            Placeholder.OrmBindlessIndex = DefaultOrmBindless;
            Placeholder.EmissiveBindlessIndex = DefaultBlackBindless;
            Placeholder.CustomBindlessIndex = DefaultWhiteBindless;

            if (!FreeMaterialSlots.empty()) {
                NewMaterial.MaterialSlotIndex = FreeMaterialSlots.back();
                FreeMaterialSlots.pop_back();
                MaterialCpuTable[NewMaterial.MaterialSlotIndex] = Placeholder;
            } else {
                NewMaterial.MaterialSlotIndex = static_cast<u32>(MaterialCpuTable.size());
                MaterialCpuTable.push_back(Placeholder);
            }
            MaterialsDirty = true;

            It = MaterialsByPath.emplace(Key, std::move(NewMaterial)).first;
        } else if (
            !It->second.CpuLease.IsValid() ||
            Assets.GetMaterialState(It->second.CpuLease) == asset::AssetLoadState::Unloaded
        ) {
            It->second.CpuLease = WaitIfLoading ? Assets.LoadMaterialSync(Key) : Assets.LoadMaterialAsync(Key);
        } else if (WaitIfLoading && Assets.GetMaterialState(It->second.CpuLease) == asset::AssetLoadState::Loading) {
            Assets.WaitAllPending();
        }

        CachedGpuMaterial& Entry = It->second;
        Entry.LastUseMark = UseMark;
        const asset::MaterialAssetPtr CpuMaterial = Assets.GetMaterial(Entry.CpuLease);
        if (!CpuMaterial) {
            return Entry.MaterialSlotIndex;
        }

        Entry.AlbedoPath = CpuMaterial->AlbedoTexturePath;
        Entry.NormalPath = CpuMaterial->NormalTexturePath;
        Entry.OrmPath = CpuMaterial->OrmTexturePath;
        Entry.EmissivePath = CpuMaterial->EmissiveTexturePath;
        Entry.CustomPath = CpuMaterial->CustomTexturePath;
        Entry.RampPath = CpuMaterial->RampTexturePath;
        Entry.FaceSdfPath = CpuMaterial->FaceSdfTexturePath;
        Entry.MatCapPath = CpuMaterial->MatCapTexturePath;
        Entry.DetailNormalPath = CpuMaterial->DetailNormalTexturePath;

        const u32 AlbedoIndex = ResolveTextureBindless(Assets, Entry.AlbedoPath, DefaultWhiteBindless, WaitIfLoading);
        const u32 NormalIndex =
            ResolveTextureBindless(Assets, Entry.NormalPath, DefaultFlatNormalBindless, WaitIfLoading);
        const u32 OrmIndex = ResolveTextureBindless(Assets, Entry.OrmPath, DefaultOrmBindless, WaitIfLoading);
        const u32 EmissiveFallback = Entry.EmissivePath.empty() ? DefaultWhiteBindless : DefaultBlackBindless;
        const u32 EmissiveIndex = ResolveTextureBindless(Assets, Entry.EmissivePath, EmissiveFallback, WaitIfLoading);
        const u32 CustomIndex = ResolveTextureBindless(Assets, Entry.CustomPath, DefaultWhiteBindless, WaitIfLoading);
        // Optional Toon LUT textures stay InvalidBindlessIndex until resident (shader falls back).
        const auto ResolveOptional = [&](const std::string& Path) {
            return Path.empty()
                ? rhi::Device::InvalidBindlessIndex
                : ResolveTextureBindless(Assets, Path, rhi::Device::InvalidBindlessIndex, WaitIfLoading);
        };
        const u32 RampIndex = ResolveOptional(Entry.RampPath);
        const u32 FaceSdfIndex = ResolveOptional(Entry.FaceSdfPath);
        const u32 MatCapIndex = ResolveOptional(Entry.MatCapPath);
        const u32 DetailNormalIndex = ResolveOptional(Entry.DetailNormalPath);

        const asset::MaterialBinaryDescription* Override = nullptr;
        if (MaterialOverrides) {
            const auto Found = MaterialOverrides->find(MaterialPath);
            Override = (Found != MaterialOverrides->end()) ? &Found->second : nullptr;
        }
        const asset::MaterialBinaryDescription& Description =
            (Override != nullptr) ? *Override : CpuMaterial->Description;

        GpuMaterialData Updated{};
        Updated.BaseColorFactor = core::Vec4{
            Description.BaseColorFactor[0],
            Description.BaseColorFactor[1],
            Description.BaseColorFactor[2],
            Description.BaseColorFactor[3],
        };
        Updated.EmissiveAndNormalScale = core::Vec4{
            Description.EmissiveFactor[0],
            Description.EmissiveFactor[1],
            Description.EmissiveFactor[2],
            Description.NormalScale,
        };
        Updated.PbrFactors = core::Vec4{
            Description.MetallicFactor,
            std::clamp(Description.RoughnessFactor, 0.045f, 1.0f),
            Description.OcclusionStrength,
            Description.AlphaCutoff,
        };
        Updated.AlbedoBindlessIndex = AlbedoIndex;
        Updated.NormalBindlessIndex = NormalIndex;
        Updated.OrmBindlessIndex = OrmIndex;
        Updated.EmissiveBindlessIndex = EmissiveIndex;
        Updated.CustomBindlessIndex = CustomIndex;
        Updated.ShadingModel = static_cast<u32>(Description.ShadingModel);
        Updated.MaterialFlags =
            (Description.AlphaMode == asset::MaterialAlphaMode::Mask ? interop::MaterialFlagAlphaMask : 0u) |
            (Description.DoubleSided != 0 ? interop::MaterialFlagDoubleSided : 0u) |
            (Description.AlphaMode == asset::MaterialAlphaMode::Blend ? interop::MaterialFlagAlphaBlend : 0u);
        Updated.PartRole = static_cast<u32>(Description.PartRole);
        const auto ToVec4 = [](const std::array<f32, 4>& Source) {
            return core::Vec4{Source[0], Source[1], Source[2], Source[3]};
        };
        Updated.CustomParams = ToVec4(Description.CustomParams);
        Updated.ToonParams = ToVec4(Description.ToonParams);
        Updated.ShadeColorFactor = ToVec4(Description.ShadeColorFactor);
        Updated.OutlineColor = ToVec4(Description.OutlineColor);
        Updated.RampBindlessIndex = RampIndex;
        Updated.FaceSdfBindlessIndex = FaceSdfIndex;
        Updated.MatCapBindlessIndex = MatCapIndex;
        Updated.ToonFlags = Description.ToonFlags;
        Updated.DielectricSpecular = ComputeDielectricSpecular(Description);
        Updated.ClearcoatParams = core::Vec4{
            std::clamp(Description.ClearcoatFactor, 0.0f, 1.0f),
            std::clamp(Description.ClearcoatRoughnessFactor, 0.045f, 1.0f),
            0.0f,
            0.0f,
        };
        Updated.DetailNormalBindlessIndex = DetailNormalIndex;
        Updated.DetailUvScale = Description.DetailUvScale;
        Updated.DetailNormalScale = Description.DetailNormalScale;

        GpuMaterialData& Destination = MaterialCpuTable[Entry.MaterialSlotIndex];
        if (Destination != Updated) {
            Destination = Updated;
            MaterialsDirty = true;
        }

        return Entry.MaterialSlotIndex;
    }
};

GpuAssetCache::GpuAssetCache()
    : Impl(std::make_unique<ImplState>()) {}

GpuAssetCache::~GpuAssetCache() {
    Shutdown();
}

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
bool GpuAssetCache::Initialize(
    rhi::Device& InDevice,
    rhi::SamplerHandle MaterialSampler,
    usize MaxUploadBytesPerFrame
) {
    if (Impl->Initialized) {
        return true;
    }

    Impl->Device = &InDevice;
    Impl->MaterialSampler = MaterialSampler;
    Impl->MaxUploadBytesPerFrame = std::max<usize>(65536u, MaxUploadBytesPerFrame);
    Impl->FrameUploadedBytes = 0;
    Impl->LastFrameUploadedBytes = 0;
    Impl->TotalUploadedBytes = 0;

    Impl->VertexArena.Reset(ImplState::InitialMaxVertices);
    Impl->ExtraArena.Reset(ImplState::InitialMaxExtraVertices);
    Impl->SkinArena.Reset(ImplState::InitialMaxSkinVertices);
    Impl->MorphArena.Reset(ImplState::InitialMaxMorphDeltas);
    Impl->IndexArena.Reset(ImplState::InitialMaxIndices);

    Impl->VertexBuffer = InDevice.CreateBuffer(
        rhi::BufferDescription{
            .SizeBytes = static_cast<u64>(ImplState::InitialMaxVertices) * sizeof(asset::PbrStaticVertex),
            .Usage = VertexArenaUsage | rhi::BufferUsage::StagingSource,
            .Memory = rhi::MemoryUsage::GpuOnly,
            .DebugName = "GlobalPbrVertexArena",
        }
    );
    Impl->ExtraVertexBuffer = InDevice.CreateBuffer(
        rhi::BufferDescription{
            .SizeBytes = static_cast<u64>(ImplState::InitialMaxExtraVertices) * sizeof(asset::ExtraMeshVertex),
            .Usage =
                rhi::BufferUsage::Storage | rhi::BufferUsage::StagingSource | rhi::BufferUsage::ShaderDeviceAddress,
            .Memory = rhi::MemoryUsage::GpuOnly,
            .DebugName = "GlobalExtraVertexArena",
        }
    );
    Impl->SkinVertexBuffer = InDevice.CreateBuffer(
        rhi::BufferDescription{
            .SizeBytes = static_cast<u64>(ImplState::InitialMaxSkinVertices) * sizeof(asset::SkinnedVertexBinary),
            .Usage =
                rhi::BufferUsage::Storage | rhi::BufferUsage::StagingSource | rhi::BufferUsage::ShaderDeviceAddress,
            .Memory = rhi::MemoryUsage::GpuOnly,
            .DebugName = "GlobalSkinVertexArena",
        }
    );
    Impl->MorphDeltaBuffer = InDevice.CreateBuffer(
        rhi::BufferDescription{
            .SizeBytes = static_cast<u64>(ImplState::InitialMaxMorphDeltas) * sizeof(asset::MorphDeltaVertexBinary),
            .Usage =
                rhi::BufferUsage::Storage | rhi::BufferUsage::StagingSource | rhi::BufferUsage::ShaderDeviceAddress,
            .Memory = rhi::MemoryUsage::GpuOnly,
            .DebugName = "GlobalMorphDeltaArena",
        }
    );
    Impl->IndexBuffer = InDevice.CreateBuffer(
        rhi::BufferDescription{
            .SizeBytes = static_cast<u64>(ImplState::InitialMaxIndices) * sizeof(u32),
            .Usage = IndexArenaUsage | rhi::BufferUsage::StagingSource,
            .Memory = rhi::MemoryUsage::GpuOnly,
            .DebugName = "GlobalPbrIndexArena",
        }
    );
    Impl->MaterialBuffer = InDevice.CreateBuffer(
        rhi::BufferDescription{
            .SizeBytes = static_cast<u64>(ImplState::MaxMaterials) * sizeof(GpuMaterialData),
            .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::ShaderDeviceAddress,
            .Memory = rhi::MemoryUsage::GpuOnly,
            .DebugName = "GlobalPbrMaterialTable",
        }
    );

    if (!Impl->VertexBuffer.IsValid() || !Impl->ExtraVertexBuffer.IsValid() || !Impl->SkinVertexBuffer.IsValid() ||
        !Impl->MorphDeltaBuffer.IsValid() || !Impl->IndexBuffer.IsValid() || !Impl->MaterialBuffer.IsValid()) {
        Shutdown();
        return false;
    }

    Impl->VertexBindlessIndex = InDevice.RegisterBindlessStorageBuffer(Impl->VertexBuffer);
    Impl->IndexBindlessIndex = InDevice.RegisterBindlessStorageBuffer(Impl->IndexBuffer);
    Impl->ExtraVertexBindlessIndex = InDevice.RegisterBindlessStorageBuffer(Impl->ExtraVertexBuffer);
    Impl->SkinVertexBindlessIndex = InDevice.RegisterBindlessStorageBuffer(Impl->SkinVertexBuffer);
    Impl->MorphDeltaBindlessIndex = InDevice.RegisterBindlessStorageBuffer(Impl->MorphDeltaBuffer);
    Impl->MaterialBindlessIndex = InDevice.RegisterBindlessStorageBuffer(Impl->MaterialBuffer);

    auto Make1x1Texture =
        [&](std::array<u8, 4> Rgba, rhi::Format PixelFormat, const char* Name, u32& OutBindless) -> rhi::TextureHandle {
        const rhi::TextureHandle Texture = InDevice.CreateTexture(
            rhi::TextureDescription{
                .Width = 1,
                .Height = 1,
                .PixelFormat = PixelFormat,
                .Usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDestination,
                .DebugName = Name,
            }
        );
        if (!Texture.IsValid() ||
            !InDevice.UploadTextureData(Texture, Rgba.data(), Rgba.size(), rhi::ResourceState::ShaderRead)) {
            return {};
        }
        OutBindless = InDevice.RegisterBindlessTexture(Texture, MaterialSampler);
        return Texture;
    };

    Impl->DefaultWhiteTexture =
        Make1x1Texture({255, 255, 255, 255}, rhi::Format::RGBA8Srgb, "DefaultWhiteTexture", Impl->DefaultWhiteBindless);
    Impl->DefaultBlackTexture =
        Make1x1Texture({0, 0, 0, 255}, rhi::Format::RGBA8Srgb, "DefaultBlackTexture", Impl->DefaultBlackBindless);
    Impl->DefaultFlatNormalTexture = Make1x1Texture(
        {128, 128, 255, 255},
        rhi::Format::RGBA8Unorm,
        "DefaultFlatNormalTexture",
        Impl->DefaultFlatNormalBindless
    );
    // Default ORM: R=Occlusion(1.0), G=Roughness(1.0), B=Metallic(1.0) so scalar factors multiply.
    Impl->DefaultOrmTexture =
        Make1x1Texture({255, 255, 255, 255}, rhi::Format::RGBA8Unorm, "DefaultOrmTexture", Impl->DefaultOrmBindless);

    // Built-in checker: 8x8 squares per UV unit. It needs a full mip chain, or the anisotropic material
    // sampler has nothing to filter with and distant floors/walls turn into moire. 64 texels per square
    // keeps the square edges sharp up close (8 texels per square read as blurry when magnified).
    const std::vector<std::vector<u8>> CheckerMips = BuildCheckerMipChain();
    Impl->CheckerTexture = InDevice.CreateTexture(
        rhi::TextureDescription{
            .Width = CheckerTextureDimension,
            .Height = CheckerTextureDimension,
            .MipLevels = static_cast<u32>(CheckerMips.size()),
            .PixelFormat = rhi::Format::RGBA8Srgb,
            .Usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDestination,
            .DebugName = "PbrCheckerTexture",
        }
    );
    std::vector<rhi::TextureUploadSlice> CheckerSlices;
    CheckerSlices.reserve(CheckerMips.size());
    for (usize Mip = 0; Mip < CheckerMips.size(); ++Mip) {
        CheckerSlices.push_back(
            rhi::TextureUploadSlice{
                .MipLevel = static_cast<u32>(Mip),
                .Pixels = CheckerMips[Mip].data(),
                .SizeBytes = CheckerMips[Mip].size(),
            }
        );
    }
    if (!Impl->CheckerTexture.IsValid() ||
        !InDevice.UploadTextureSubresources(Impl->CheckerTexture, CheckerSlices, rhi::ResourceState::ShaderRead)) {
        Shutdown();
        return false;
    }
    Impl->CheckerBindless = InDevice.RegisterBindlessTexture(Impl->CheckerTexture, MaterialSampler);

    // Seed built-in materials [0 = Solid Default, 1 = Checkerboard Default].
    Impl->MaterialCpuTable.clear();
    Impl->FreeMaterialSlots.clear();
    GpuMaterialData SolidMaterial{};
    SolidMaterial.PbrFactors = core::Vec4{0.05f, 0.55f, 1.0f, 0.5f};
    SolidMaterial.AlbedoBindlessIndex = Impl->DefaultWhiteBindless;
    SolidMaterial.NormalBindlessIndex = Impl->DefaultFlatNormalBindless;
    SolidMaterial.OrmBindlessIndex = Impl->DefaultOrmBindless;
    SolidMaterial.EmissiveBindlessIndex = Impl->DefaultBlackBindless;
    SolidMaterial.CustomBindlessIndex = Impl->DefaultWhiteBindless;
    Impl->DefaultSolidMaterialIndex = 0;
    Impl->MaterialCpuTable.push_back(SolidMaterial);

    GpuMaterialData CheckerMaterial = SolidMaterial;
    CheckerMaterial.AlbedoBindlessIndex = Impl->CheckerBindless;
    Impl->DefaultCheckerMaterialIndex = 1;
    Impl->MaterialCpuTable.push_back(CheckerMaterial);
    Impl->MaterialsDirty = true;

    // Upload the built-in primitives into the unified arena.
    const ProceduralGeometryAtlas Atlas = BuildProceduralGeometryAtlas();
    std::vector<asset::PbrStaticVertex> ProceduralVertices(Atlas.Vertices.size());
    for (usize Index = 0; Index < Atlas.Vertices.size(); ++Index) {
        const StaticMeshVertex& Source = Atlas.Vertices[Index];
        const core::Vec3 Normal =
            glm::length(Source.Normal) > 1e-5f ? glm::normalize(Source.Normal) : core::Vec3{0.0f, 1.0f, 0.0f};
        const core::Vec3 Axis =
            (std::abs(Normal.y) < 0.99f) ? core::Vec3{0.0f, 1.0f, 0.0f} : core::Vec3{1.0f, 0.0f, 0.0f};
        const core::Vec3 Tangent = glm::normalize(glm::cross(Axis, Normal));
        ProceduralVertices[Index].Position = {Source.Position.x, Source.Position.y, Source.Position.z};
        ProceduralVertices[Index].Normal = {Normal.x, Normal.y, Normal.z};
        ProceduralVertices[Index].Tangent = {Tangent.x, Tangent.y, Tangent.z, 1.0f};
        ProceduralVertices[Index].Uv0 = {Source.Uv.x, Source.Uv.y};
    }

    u32 ProceduralVertexOffset = 0;
    u32 ProceduralIndexOffset = 0;
    (void)Impl->VertexArena.Allocate(static_cast<u32>(ProceduralVertices.size()), ProceduralVertexOffset);
    (void)Impl->IndexArena.Allocate(static_cast<u32>(Atlas.Indices.size()), ProceduralIndexOffset);

    if (!InDevice.UploadBufferData(
            Impl->VertexBuffer,
            ProceduralVertices.data(),
            ProceduralVertices.size() * sizeof(asset::PbrStaticVertex),
            static_cast<usize>(ProceduralVertexOffset) * sizeof(asset::PbrStaticVertex)
        ) ||
        !InDevice.UploadBufferData(
            Impl->IndexBuffer,
            Atlas.Indices.data(),
            Atlas.Indices.size() * sizeof(u32),
            static_cast<usize>(ProceduralIndexOffset) * sizeof(u32)
        )) {
        Shutdown();
        return false;
    }

    // Bounding sphere radius per RenderMeshKind, with a little slack:
    // Box, Sphere, Plane, Capsule, Cylinder, Cone, Ramp.
    constexpr std::array<f32, RenderMeshKindCount> ProceduralRadii = {0.9f, 0.6f, 0.75f, 1.05f, 0.75f, 0.75f, 0.9f};
    for (usize KindIndex = 0; KindIndex < RenderMeshKindCount; ++KindIndex) {
        const MeshSlice& Slice = Atlas.Slices[KindIndex];
        GpuSubmeshDrawSlice ProceduralSlice{
            .FirstIndex = ProceduralIndexOffset + Slice.FirstIndex,
            .IndexCount = Slice.IndexCount,
            .BaseVertex = static_cast<i32>(ProceduralVertexOffset) + Slice.VertexOffset,
            .ExtraVertexBase = 0,
            .MaterialIndex = Impl->DefaultCheckerMaterialIndex,
            .VertexFlags = 0,
            .LodCount = 1,
            .LocalSphereCenter = core::Vec3{0.0f, 0.0f, 0.0f},
            .LocalSphereRadius = ProceduralRadii[KindIndex],
        };
        ProceduralSlice.Lods[0] = GpuLodDrawRange{
            .FirstIndex = ProceduralSlice.FirstIndex,
            .IndexCount = ProceduralSlice.IndexCount,
            .ScreenError = 0.0f,
        };
        Impl->ProceduralSlices[KindIndex] = ProceduralSlice;
    }

    Impl->Initialized = true;
    SyncMaterialBuffer();
    return true;
}

void GpuAssetCache::Shutdown() {
    if (!Impl || !Impl->Initialized) {
        return;
    }

    rhi::Device& Device = *Impl->Device;
    for (auto& [Key, Entry] : Impl->TexturesByPath) {
        if (Entry.BindlessIndex != rhi::Device::InvalidBindlessIndex) {
            if (Entry.IsCubemap) {
                Device.UnregisterBindlessCubemap(Entry.BindlessIndex);
            } else {
                Device.UnregisterBindlessTexture(Entry.BindlessIndex);
            }
        }
        if (Entry.GpuTexture.IsValid()) {
            Device.DestroyTexture(Entry.GpuTexture);
        }
    }
    Impl->TexturesByPath.clear();
    Impl->MaterialsByPath.clear();
    Impl->FreeMaterialSlots.clear();
    Impl->MeshesByPath.clear();
    Impl->PendingArenaFrees.clear();

    auto CleanupDefaultTexture = [&](rhi::TextureHandle& Texture, u32& Bindless) {
        if (Bindless != rhi::Device::InvalidBindlessIndex) {
            Device.UnregisterBindlessTexture(Bindless);
            Bindless = rhi::Device::InvalidBindlessIndex;
        }
        if (Texture.IsValid()) {
            Device.DestroyTexture(Texture);
            Texture = {};
        }
    };

    CleanupDefaultTexture(Impl->DefaultWhiteTexture, Impl->DefaultWhiteBindless);
    CleanupDefaultTexture(Impl->DefaultBlackTexture, Impl->DefaultBlackBindless);
    CleanupDefaultTexture(Impl->DefaultFlatNormalTexture, Impl->DefaultFlatNormalBindless);
    CleanupDefaultTexture(Impl->DefaultOrmTexture, Impl->DefaultOrmBindless);
    CleanupDefaultTexture(Impl->CheckerTexture, Impl->CheckerBindless);

    for (u32* Slot : {&Impl->VertexBindlessIndex, &Impl->IndexBindlessIndex}) {
        if (*Slot != rhi::Device::InvalidBindlessIndex) {
            Device.UnregisterBindlessStorageBuffer(*Slot);
            *Slot = rhi::Device::InvalidBindlessIndex;
        }
    }
    if (Impl->ExtraVertexBindlessIndex != rhi::Device::InvalidBindlessIndex) {
        Device.UnregisterBindlessStorageBuffer(Impl->ExtraVertexBindlessIndex);
        Impl->ExtraVertexBindlessIndex = rhi::Device::InvalidBindlessIndex;
    }
    if (Impl->SkinVertexBindlessIndex != rhi::Device::InvalidBindlessIndex) {
        Device.UnregisterBindlessStorageBuffer(Impl->SkinVertexBindlessIndex);
        Impl->SkinVertexBindlessIndex = rhi::Device::InvalidBindlessIndex;
    }
    if (Impl->MorphDeltaBindlessIndex != rhi::Device::InvalidBindlessIndex) {
        Device.UnregisterBindlessStorageBuffer(Impl->MorphDeltaBindlessIndex);
        Impl->MorphDeltaBindlessIndex = rhi::Device::InvalidBindlessIndex;
    }
    if (Impl->MaterialBindlessIndex != rhi::Device::InvalidBindlessIndex) {
        Device.UnregisterBindlessStorageBuffer(Impl->MaterialBindlessIndex);
        Impl->MaterialBindlessIndex = rhi::Device::InvalidBindlessIndex;
    }

    Device.DestroyBuffer(Impl->VertexBuffer);
    Device.DestroyBuffer(Impl->ExtraVertexBuffer);
    Device.DestroyBuffer(Impl->SkinVertexBuffer);
    Device.DestroyBuffer(Impl->MorphDeltaBuffer);
    Device.DestroyBuffer(Impl->IndexBuffer);
    Device.DestroyBuffer(Impl->MaterialBuffer);
    Impl->VertexBuffer = {};
    Impl->ExtraVertexBuffer = {};
    Impl->SkinVertexBuffer = {};
    Impl->MorphDeltaBuffer = {};
    Impl->IndexBuffer = {};
    Impl->MaterialBuffer = {};

    Impl->Device = nullptr;
    Impl->Initialized = false;
}

bool GpuAssetCache::IsInitialized() const noexcept {
    return Impl && Impl->Initialized;
}

void GpuAssetCache::BeginFrameUploads() {
    if (Impl) {
        Impl->LastFrameUploadedBytes = Impl->FrameUploadedBytes;
        Impl->FrameUploadedBytes = 0;
        Impl->DrainCompletedArenaFrees();
    }
}

GpuSubmeshDrawSlice GpuAssetCache::GetProceduralSlice(RenderMeshKind Kind, bool UseCheckerboard) const noexcept {
    const auto Index = static_cast<usize>(Kind);
    GpuSubmeshDrawSlice Slice = Impl->ProceduralSlices[Index < RenderMeshKindCount ? Index : 0u];
    Slice.MaterialIndex = UseCheckerboard ? Impl->DefaultCheckerMaterialIndex : Impl->DefaultSolidMaterialIndex;
    return Slice;
}

u32 GpuAssetCache::ResolveMaterial(asset::AssetManager& Assets, std::string_view MaterialPath, bool WaitIfLoading) {
    PLANA_PROFILE_SCOPE("GpuAssetCache::ResolveMaterial");
    if (!IsInitialized()) {
        return 0u;
    }
    return Impl->ResolveMaterialIndex(Assets, MaterialPath, WaitIfLoading);
}

bool GpuAssetCache::IsMaterialDoubleSided(u32 MaterialIndex) const noexcept {
    if (!IsInitialized() || MaterialIndex >= Impl->MaterialCpuTable.size()) {
        return false;
    }
    return (Impl->MaterialCpuTable[MaterialIndex].MaterialFlags & interop::MaterialFlagDoubleSided) != 0u;
}

bool GpuAssetCache::IsMaterialAlphaBlend(u32 MaterialIndex) const noexcept {
    if (!IsInitialized() || MaterialIndex >= Impl->MaterialCpuTable.size()) {
        return false;
    }
    return (Impl->MaterialCpuTable[MaterialIndex].MaterialFlags & interop::MaterialFlagAlphaBlend) != 0u;
}

void GpuAssetCache::SetMaterialOverrides(std::shared_ptr<const MaterialOverrideMap> Overrides) noexcept {
    Impl->MaterialOverrides = std::move(Overrides);
}

const GpuMaterialData* GpuAssetCache::FindMaterialData(u32 MaterialIndex) const noexcept {
    if (!IsInitialized() || MaterialIndex >= Impl->MaterialCpuTable.size()) {
        return nullptr;
    }
    return &Impl->MaterialCpuTable[MaterialIndex];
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
    if (!MeshEntry.CpuLease.IsValid() || Assets.GetMeshState(MeshEntry.CpuLease) == asset::AssetLoadState::Unloaded) {
        MeshEntry.CpuLease = WaitIfLoading ? Assets.LoadMeshSync(Key) : Assets.LoadMeshAsync(Key);
    } else if (WaitIfLoading && Assets.GetMeshState(MeshEntry.CpuLease) == asset::AssetLoadState::Loading) {
        Assets.WaitAllPending();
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

        // Frees whatever this upload allocated unless it committed, so every early return leaves the arenas as
        // they were.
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

void GpuAssetCache::SyncMaterialBuffer() {
    if (!IsInitialized() || !Impl->MaterialsDirty || Impl->MaterialCpuTable.empty()) {
        return;
    }
    PLANA_PROFILE_SCOPE("GpuAssetCache::SyncMaterialBuffer");
    (void)Impl->Device->UploadBufferData(
        Impl->MaterialBuffer,
        Impl->MaterialCpuTable.data(),
        Impl->MaterialCpuTable.size() * sizeof(GpuMaterialData),
        0
    );
    Impl->MaterialsDirty = false;
}

u32 GpuAssetCache::EvictUnreferenced(const asset::AssetManager& Assets) {
    if (!IsInitialized()) {
        return 0;
    }
    return Impl->RetireWhere(
        [&](const CachedGpuMesh& Mesh) {
            return Assets.GetMeshState(Mesh.CpuLease) == asset::AssetLoadState::Unloaded;
        },
        [&](const CachedGpuMaterial& Material) {
            return Assets.GetMaterialState(Material.CpuLease) == asset::AssetLoadState::Unloaded;
        },
        [&](const CachedGpuTexture& Texture) {
            return Assets.GetTextureState(Texture.CpuLease) == asset::AssetLoadState::Unloaded;
        }
    );
}

void GpuAssetCache::MarkAllUnused() {
    if (IsInitialized()) {
        ++Impl->UseMark;
    }
}

u32 GpuAssetCache::ReleaseUnused(std::span<const std::string> ReferencedPaths) {
    if (!IsInitialized()) {
        return 0;
    }
    const u64 Mark = Impl->UseMark;
    const auto IsReferenced = [&](std::string_view Key) {
        return std::ranges::any_of(ReferencedPaths, [Key](std::string_view Path) {
            return Key.starts_with(Path) && (Key.size() == Path.size() || Key[Path.size()] == '/');
        });
    };
    const auto KeepMaterial = [&](const std::string& Path) {
        if (const auto Found = Impl->MaterialsByPath.find(Path); Found != Impl->MaterialsByPath.end()) {
            Found->second.LastUseMark = Mark;
        }
    };
    const auto KeepTexture = [&](const std::string& Path) {
        if (const auto Found = Impl->TexturesByPath.find(Path); Found != Impl->TexturesByPath.end()) {
            Found->second.LastUseMark = Mark;
        }
    };
    // A kept mesh keeps its materials, and a kept material its textures, though nothing drew them this frame.
    for (auto& [Key, Mesh] : Impl->MeshesByPath) {
        if (Mesh.LastUseMark == Mark || IsReferenced(Key)) {
            Mesh.LastUseMark = Mark;
            std::ranges::for_each(Mesh.MaterialSlotPaths, KeepMaterial);
        }
    }
    for (auto& [Key, Material] : Impl->MaterialsByPath) {
        if (Material.LastUseMark == Mark || IsReferenced(Key)) {
            Material.LastUseMark = Mark;
            for (const std::string* Path :
                 {&Material.AlbedoPath,
                  &Material.NormalPath,
                  &Material.OrmPath,
                  &Material.EmissivePath,
                  &Material.CustomPath,
                  &Material.RampPath,
                  &Material.FaceSdfPath,
                  &Material.MatCapPath,
                  &Material.DetailNormalPath}) {
                KeepTexture(*Path);
            }
        }
    }
    for (auto& [Key, Texture] : Impl->TexturesByPath) {
        if (IsReferenced(Key)) {
            Texture.LastUseMark = Mark;
        }
    }
    return Impl->RetireWhere(
        [Mark](const CachedGpuMesh& Mesh) {
            return Mesh.LastUseMark != Mark;
        },
        [Mark](const CachedGpuMaterial& Material) {
            return Material.LastUseMark != Mark;
        },
        [Mark](const CachedGpuTexture& Texture) {
            return Texture.LastUseMark != Mark;
        }
    );
}

rhi::BufferHandle GpuAssetCache::GetVertexBuffer() const noexcept {
    return Impl ? Impl->VertexBuffer : rhi::BufferHandle{};
}

rhi::BufferHandle GpuAssetCache::GetIndexBuffer() const noexcept {
    return Impl ? Impl->IndexBuffer : rhi::BufferHandle{};
}

rhi::BufferHandle GpuAssetCache::GetExtraVertexBuffer() const noexcept {
    return Impl ? Impl->ExtraVertexBuffer : rhi::BufferHandle{};
}

rhi::BufferHandle GpuAssetCache::GetSkinVertexBuffer() const noexcept {
    return Impl ? Impl->SkinVertexBuffer : rhi::BufferHandle{};
}

rhi::BufferHandle GpuAssetCache::GetMorphDeltaBuffer() const noexcept {
    return Impl ? Impl->MorphDeltaBuffer : rhi::BufferHandle{};
}

rhi::BufferHandle GpuAssetCache::GetMaterialBuffer() const noexcept {
    return Impl ? Impl->MaterialBuffer : rhi::BufferHandle{};
}

u32 GpuAssetCache::GetVertexBindlessIndex() const noexcept {
    return Impl ? Impl->VertexBindlessIndex : rhi::Device::InvalidBindlessIndex;
}

u32 GpuAssetCache::GetIndexBindlessIndex() const noexcept {
    return Impl ? Impl->IndexBindlessIndex : rhi::Device::InvalidBindlessIndex;
}

u32 GpuAssetCache::GetVertexCapacity() const noexcept {
    return Impl ? Impl->VertexArena.GetCapacity() : 0u;
}

u64 GpuAssetCache::GetGeometryRevision() const noexcept {
    return Impl ? Impl->GeometryRevision : 0u;
}

u32 GpuAssetCache::GetExtraVertexBindlessIndex() const noexcept {
    return Impl ? Impl->ExtraVertexBindlessIndex : rhi::Device::InvalidBindlessIndex;
}

u32 GpuAssetCache::GetSkinVertexBindlessIndex() const noexcept {
    return Impl ? Impl->SkinVertexBindlessIndex : rhi::Device::InvalidBindlessIndex;
}

u32 GpuAssetCache::GetMorphDeltaBindlessIndex() const noexcept {
    return Impl ? Impl->MorphDeltaBindlessIndex : rhi::Device::InvalidBindlessIndex;
}

u32 GpuAssetCache::GetMaterialBindlessIndex() const noexcept {
    return Impl ? Impl->MaterialBindlessIndex : rhi::Device::InvalidBindlessIndex;
}

u32 GpuAssetCache::ResolveTexture(asset::AssetManager& Assets, std::string_view LogicalPath, bool WaitIfLoading) {
    if (!Impl) {
        return rhi::Device::InvalidBindlessIndex;
    }
    return Impl->ResolveTextureBindless(Assets, LogicalPath, rhi::Device::InvalidBindlessIndex, WaitIfLoading);
}

u32 GpuAssetCache::GetDefaultWhiteBindlessIndex() const noexcept {
    return Impl ? Impl->DefaultWhiteBindless : rhi::Device::InvalidBindlessIndex;
}

usize GpuAssetCache::GetLastFrameUploadedBytes() const noexcept {
    return Impl ? Impl->LastFrameUploadedBytes : 0u;
}

core::Json GpuAssetCache::Inspect() const {
    if (!Impl) {
        return core::Json{{"subsystem", "plana::render::GpuAssetCache"}, {"initialized", false}};
    }
    return core::Json{
        {"subsystem", "plana::render::GpuAssetCache"},
        {"initialized", Impl->Initialized},
        {"cached_meshes", Impl->MeshesByPath.size()},
        {"cached_textures", Impl->TexturesByPath.size()},
        {"cached_materials", Impl->MaterialCpuTable.size()},
        {"vertex_arena_used", Impl->VertexArena.GetHighWaterMark()},
        {"vertex_arena_capacity", Impl->VertexArena.GetCapacity()},
        {"index_arena_used", Impl->IndexArena.GetHighWaterMark()},
        {"index_arena_capacity", Impl->IndexArena.GetCapacity()},
        {"extra_arena_used", Impl->ExtraArena.GetHighWaterMark()},
        {"extra_arena_capacity", Impl->ExtraArena.GetCapacity()},
        {"skin_arena_used", Impl->SkinArena.GetHighWaterMark()},
        {"skin_arena_capacity", Impl->SkinArena.GetCapacity()},
        {"morph_arena_used", Impl->MorphArena.GetHighWaterMark()},
        {"morph_arena_capacity", Impl->MorphArena.GetCapacity()},
        {"last_frame_uploaded_bytes", Impl->LastFrameUploadedBytes},
        {"total_uploaded_bytes", Impl->TotalUploadedBytes},
    };
}

}  // namespace plana::render
