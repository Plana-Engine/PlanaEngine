#include "plana/render/GpuAssetCache.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <nlohmann/json.hpp>
#include <unordered_map>
#include <utility>
#include <vector>

#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/render/ProceduralGeometry.h"
#include "plana/render/ShaderInterop.h"

namespace plana::render {

namespace {

rhi::Format ToRhiTextureFormat(asset::CookedPixelFormat Fmt) noexcept {
    switch (Fmt) {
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
        default:
            return rhi::Format::RGBA8Unorm;
    }
}

constexpr u32 CheckerTextureDim = 512;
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
    constexpr u32 SquareTexels = CheckerTextureDim / CheckerSquaresPerUv;
    std::vector<f32> Linear(static_cast<usize>(CheckerTextureDim) * CheckerTextureDim);
    for (u32 Py = 0; Py < CheckerTextureDim; ++Py) {
        for (u32 Px = 0; Px < CheckerTextureDim; ++Px) {
            const bool Bright = (((Px / SquareTexels) + (Py / SquareTexels)) % 2u) == 0u;
            Linear[static_cast<usize>(Py) * CheckerTextureDim + Px] = SrgbToLinear(Bright ? 245u : 172u);
        }
    }

    std::vector<std::vector<u8>> Mips;
    u32 Dim = CheckerTextureDim;
    while (true) {
        std::vector<u8>& Pixels = Mips.emplace_back(static_cast<usize>(Dim) * Dim * 4u, 255u);
        for (usize Idx = 0; Idx < Linear.size(); ++Idx) {
            const u8 Val = LinearToSrgb(Linear[Idx]);
            Pixels[Idx * 4u + 0u] = Val;
            Pixels[Idx * 4u + 1u] = Val;
            Pixels[Idx * 4u + 2u] = Val;
        }
        if (Dim == 1u) {
            break;
        }
        const u32 Half = Dim / 2u;
        std::vector<f32> Next(static_cast<usize>(Half) * Half);
        for (u32 Py = 0; Py < Half; ++Py) {
            for (u32 Px = 0; Px < Half; ++Px) {
                const usize Src = static_cast<usize>(Py) * 2u * Dim + static_cast<usize>(Px) * 2u;
                Next[static_cast<usize>(Py) * Half + Px] =
                    0.25f * (Linear[Src] + Linear[Src + 1u] + Linear[Src + Dim] + Linear[Src + Dim + 1u]);
            }
        }
        Linear = std::move(Next);
        Dim = Half;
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

        for (usize Idx = 0; Idx < BlockCount; ++Idx) {
            if (Blocks[Idx].Count >= Count) {
                OutOffset = Blocks[Idx].Offset;
                if (Blocks[Idx].Count == Count) {
                    const usize TailCount = BlockCount - Idx - 1u;
                    if (TailCount > 0) {
                        std::memmove(Blocks.data() + Idx, Blocks.data() + Idx + 1u, TailCount * sizeof(RangeBlock));
                    }
                    --BlockCount;
                } else {
                    Blocks[Idx].Offset += Count;
                    Blocks[Idx].Count -= Count;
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

        usize InsertIdx = 0;
        while (InsertIdx < BlockCount && Blocks[InsertIdx].Offset < Offset) {
            ++InsertIdx;
        }
        const usize TailCount = BlockCount - InsertIdx;
        if (TailCount > 0) {
            std::memmove(Blocks.data() + InsertIdx + 1u, Blocks.data() + InsertIdx, TailCount * sizeof(RangeBlock));
        }
        Blocks[InsertIdx] = RangeBlock{.Offset = Offset, .Count = Count};
        ++BlockCount;

        // Coalesce adjacent or overlapping free blocks in-place.
        usize WriteIdx = 0;
        for (usize ReadIdx = 1; ReadIdx < BlockCount; ++ReadIdx) {
            RangeBlock& Prev = Blocks[WriteIdx];
            const RangeBlock& Curr = Blocks[ReadIdx];
            if (Prev.Offset + Prev.Count >= Curr.Offset) {
                const u32 MergedEnd = std::max(Prev.Offset + Prev.Count, Curr.Offset + Curr.Count);
                Prev.Count = MergedEnd - Prev.Offset;
            } else {
                ++WriteIdx;
                Blocks[WriteIdx] = Curr;
            }
        }
        BlockCount = WriteIdx + 1u;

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
    asset::TextureAssetHandle CpuHandle{};
    rhi::TextureHandle GpuTexture{};
    u32 BindlessIndex = rhi::Device::InvalidBindlessIndex;
    bool IsCubemap = false;
    bool Uploaded = false;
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
    asset::MaterialAssetHandle CpuHandle{};
    u32 MaterialSlotIndex = 0;
    std::string AlbedoPath;
    std::string NormalPath;
    std::string OrmPath;
    std::string EmissivePath;
    std::string CustomPath;
    std::string RampPath;
    std::string FaceSdfPath;
    std::string MatCapPath;
    bool FullyResolved = false;
};

struct TransparentStringHash {
    using is_transparent = void;

    [[nodiscard]] usize operator()(std::string_view Txt) const noexcept {
        return std::hash<std::string_view>{}(Txt);
    }
    [[nodiscard]] usize operator()(const std::string& Txt) const noexcept {
        return std::hash<std::string_view>{}(Txt);
    }
    [[nodiscard]] usize operator()(const char* Txt) const noexcept {
        return std::hash<std::string_view>{}(Txt);
    }
};

struct CachedGpuMesh {
    asset::MeshAssetHandle CpuHandle{};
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
};

}  // namespace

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
    u32 ExtraVertexBindlessIndex = rhi::Device::InvalidBindlessIndex;
    u32 SkinVertexBindlessIndex = rhi::Device::InvalidBindlessIndex;
    u32 MorphDeltaBindlessIndex = rhi::Device::InvalidBindlessIndex;
    u32 MaterialBindlessIndex = rhi::Device::InvalidBindlessIndex;

    LinearWithFreeListAllocator VertexArena;
    LinearWithFreeListAllocator ExtraArena;
    LinearWithFreeListAllocator SkinArena;
    LinearWithFreeListAllocator MorphArena;
    LinearWithFreeListAllocator IndexArena;

    rhi::TextureHandle DefaultWhiteTex{};
    rhi::TextureHandle DefaultBlackTex{};
    rhi::TextureHandle DefaultFlatNormalTex{};
    rhi::TextureHandle DefaultOrmTex{};
    rhi::TextureHandle CheckerTex{};
    u32 DefaultWhiteBindless = rhi::Device::InvalidBindlessIndex;
    u32 DefaultBlackBindless = rhi::Device::InvalidBindlessIndex;
    u32 DefaultFlatNormalBindless = rhi::Device::InvalidBindlessIndex;
    u32 DefaultOrmBindless = rhi::Device::InvalidBindlessIndex;
    u32 CheckerBindless = rhi::Device::InvalidBindlessIndex;

    std::array<GpuSubmeshDrawSlice, RenderMeshKindCount> ProceduralSlices{};
    u32 DefaultSolidMaterialIdx = 0;
    u32 DefaultCheckerMaterialIdx = 1;

    std::vector<GpuMaterialData> MaterialCpuTable;
    std::vector<u32> FreeMaterialSlots;
    bool MaterialsDirty = true;

    std::unordered_map<std::string, CachedGpuTexture, TransparentStringHash, std::equal_to<>> TexturesByPath;
    std::unordered_map<std::string, CachedGpuMaterial, TransparentStringHash, std::equal_to<>> MaterialsByPath;
    // Live material look overrides (RenderScene::MaterialOverrides); ResolveMaterialIndex prefers them.
    std::shared_ptr<const MaterialOverrideMap> MaterialOverrides;
    std::unordered_map<std::string, CachedGpuMesh, TransparentStringHash, std::equal_to<>> MeshesByPath;
    std::vector<DeferredArenaFreeEntry> PendingArenaFrees;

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

    void DrainCompletedArenaFrees() {
        if (Device == nullptr || PendingArenaFrees.empty()) {
            return;
        }
        const u64 CompletedVal = Device->GetCompletedTimelineValue();
        std::erase_if(PendingArenaFrees, [&](const DeferredArenaFreeEntry& Item) {
            if (CompletedVal < Item.RetireTimelineValue) {
                return false;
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
        const rhi::BufferHandle NewBuf = Device->CreateBuffer(
            rhi::BufferDesc{
                .SizeBytes = static_cast<u64>(NewCapacityCount) * ElementBytes,
                .Usage = Usage | rhi::BufferUsage::StagingSrc,
                .Memory = rhi::MemoryUsage::GpuOnly,
                .DebugName = DebugName,
            }
        );
        if (!NewBuf.IsValid()) {
            return false;
        }

        if (Handle.IsValid() && OldUsedCount > 0) {
            const u64 CopyBytes = static_cast<u64>(OldUsedCount) * ElementBytes;
            (void)Device->ImmediateSubmit([&](rhi::CommandList& Cmd) {
                Cmd.BufferTransition(Handle, SteadyState, rhi::ResourceState::TransferSrc);
                Cmd.CopyBuffer(Handle, NewBuf, CopyBytes, 0, 0);
                Cmd.BufferTransition(NewBuf, rhi::ResourceState::TransferDst, SteadyState);
            });
        }

        if (OptionalBindlessSlot != nullptr) {
            if (*OptionalBindlessSlot != rhi::Device::InvalidBindlessIndex) {
                Device->UnregisterBindlessStorageBuffer(*OptionalBindlessSlot);
            }
            *OptionalBindlessSlot = Device->RegisterBindlessStorageBuffer(NewBuf);
        }

        if (Handle.IsValid()) {
            Device->DestroyBuffer(Handle);
        }
        Handle = NewBuf;
        return true;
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
        if (!Entry.CpuHandle.IsValid() || Assets.GetTextureState(Entry.CpuHandle) == asset::AssetLoadState::Unloaded) {
            Entry.CpuHandle = WaitIfLoading ? Assets.LoadTextureSync(Key) : Assets.RequestTextureAsync(Key);
        } else if (WaitIfLoading && Assets.GetTextureState(Entry.CpuHandle) == asset::AssetLoadState::Loading) {
            Assets.WaitAllPending();
        }

        if (Entry.Uploaded && Entry.BindlessIndex != rhi::Device::InvalidBindlessIndex) {
            return Entry.BindlessIndex;
        }

        const asset::TextureAssetPtr CpuTex = Assets.GetTexture(Entry.CpuHandle);
        if (!CpuTex || CpuTex->Mips.empty()) {
            return FallbackBindless;
        }

        usize TotalBytes = 0;
        for (const asset::TextureMipPayload& Mip : CpuTex->Mips) {
            TotalBytes += Mip.Pixels.size();
        }
        if (!CanAffordUpload(TotalBytes, WaitIfLoading)) {
            return FallbackBindless;
        }

        const rhi::TextureHandle GpuTex = Device->CreateTexture(
            rhi::TextureDesc{
                .Width = CpuTex->Header.Width,
                .Height = CpuTex->Header.Height,
                .MipLevels = CpuTex->Header.MipLevels,
                .ArrayLayers = std::max(1u, CpuTex->Header.ArrayLayers),
                .Dimension =
                    CpuTex->Header.IsCubemap != 0 ? rhi::TextureDimension::TexCube : rhi::TextureDimension::Tex2D,
                .PixelFormat = ToRhiTextureFormat(CpuTex->Header.PixelFormat),
                .Usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst,
                .DebugName = Key,
            }
        );
        if (!GpuTex.IsValid()) {
            return FallbackBindless;
        }

        std::vector<rhi::TextureUploadSlice> Slices;
        Slices.reserve(CpuTex->Mips.size());
        for (const asset::TextureMipPayload& Mip : CpuTex->Mips) {
            Slices.push_back(
                rhi::TextureUploadSlice{
                    .MipLevel = Mip.MipLevel,
                    .ArrayLayer = Mip.ArrayLayer,
                    .Pixels = Mip.Pixels.data(),
                    .SizeBytes = Mip.Pixels.size(),
                }
            );
        }

        if (!Device->UploadTextureSubresources(GpuTex, Slices, rhi::ResourceState::ShaderRead)) {
            Device->DestroyTexture(GpuTex);
            return FallbackBindless;
        }

        const bool IsCube = (CpuTex->Header.IsCubemap != 0);
        const u32 BoundSlot = IsCube ? Device->RegisterBindlessCubemap(GpuTex, MaterialSampler)
                                     : Device->RegisterBindlessTexture(GpuTex, MaterialSampler);
        if (BoundSlot == rhi::Device::InvalidBindlessIndex) {
            Device->DestroyTexture(GpuTex);
            return FallbackBindless;
        }

        Entry.GpuTexture = GpuTex;
        Entry.IsCubemap = IsCube;
        Entry.BindlessIndex = BoundSlot;
        Entry.Uploaded = true;
        FrameUploadedBytes += TotalBytes;
        TotalUploadedBytes += TotalBytes;
        return Entry.BindlessIndex;
    }

    u32 ResolveMaterialIndex(asset::AssetManager& Assets, std::string_view MaterialPath, bool WaitIfLoading) {
        if (MaterialPath.empty()) {
            return DefaultSolidMaterialIdx;
        }
        if (MaterialPath == BuiltinCheckerMaterialPath) {
            return DefaultCheckerMaterialIdx;
        }

        const std::string Key(MaterialPath);
        auto It = MaterialsByPath.find(Key);
        if (It == MaterialsByPath.end()) {
            if (FreeMaterialSlots.empty() && MaterialCpuTable.size() >= MaxMaterials) {
                return DefaultSolidMaterialIdx;
            }
            CachedGpuMaterial NewMaterial{};
            NewMaterial.CpuHandle = WaitIfLoading ? Assets.LoadMaterialSync(Key) : Assets.RequestMaterialAsync(Key);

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
            !It->second.CpuHandle.IsValid() ||
            Assets.GetMaterialState(It->second.CpuHandle) == asset::AssetLoadState::Unloaded
        ) {
            It->second.CpuHandle = WaitIfLoading ? Assets.LoadMaterialSync(Key) : Assets.RequestMaterialAsync(Key);
        } else if (WaitIfLoading && Assets.GetMaterialState(It->second.CpuHandle) == asset::AssetLoadState::Loading) {
            Assets.WaitAllPending();
        }

        CachedGpuMaterial& Entry = It->second;
        const asset::MaterialAssetPtr CpuMaterial = Assets.GetMaterial(Entry.CpuHandle);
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

        const u32 AlbedoIdx = ResolveTextureBindless(Assets, Entry.AlbedoPath, DefaultWhiteBindless, WaitIfLoading);
        const u32 NormalIdx =
            ResolveTextureBindless(Assets, Entry.NormalPath, DefaultFlatNormalBindless, WaitIfLoading);
        const u32 OrmIdx = ResolveTextureBindless(Assets, Entry.OrmPath, DefaultOrmBindless, WaitIfLoading);
        const u32 EmissiveFallback = Entry.EmissivePath.empty() ? DefaultWhiteBindless : DefaultBlackBindless;
        const u32 EmissiveIdx = ResolveTextureBindless(Assets, Entry.EmissivePath, EmissiveFallback, WaitIfLoading);
        const u32 CustomIdx = ResolveTextureBindless(Assets, Entry.CustomPath, DefaultWhiteBindless, WaitIfLoading);
        // Optional Toon LUT textures stay InvalidBindlessIndex until resident (shader falls back).
        const auto ResolveOptional = [&](const std::string& Path) {
            return Path.empty()
                ? rhi::Device::InvalidBindlessIndex
                : ResolveTextureBindless(Assets, Path, rhi::Device::InvalidBindlessIndex, WaitIfLoading);
        };
        const u32 RampIdx = ResolveOptional(Entry.RampPath);
        const u32 FaceSdfIdx = ResolveOptional(Entry.FaceSdfPath);
        const u32 MatCapIdx = ResolveOptional(Entry.MatCapPath);

        const asset::MaterialBinaryDesc* Override = nullptr;
        if (MaterialOverrides) {
            const auto Found = MaterialOverrides->find(MaterialPath);
            Override = (Found != MaterialOverrides->end()) ? &Found->second : nullptr;
        }
        const asset::MaterialBinaryDesc& Desc = (Override != nullptr) ? *Override : CpuMaterial->Desc;

        GpuMaterialData Updated{};
        Updated.BaseColorFactor = core::Vec4{
            Desc.BaseColorFactor[0],
            Desc.BaseColorFactor[1],
            Desc.BaseColorFactor[2],
            Desc.BaseColorFactor[3],
        };
        Updated.EmissiveAndNormalScale = core::Vec4{
            Desc.EmissiveFactor[0],
            Desc.EmissiveFactor[1],
            Desc.EmissiveFactor[2],
            Desc.NormalScale,
        };
        Updated.PbrFactors = core::Vec4{
            Desc.MetallicFactor,
            std::clamp(Desc.RoughnessFactor, 0.045f, 1.0f),
            Desc.OcclusionStrength,
            Desc.AlphaCutoff,
        };
        Updated.AlbedoBindlessIndex = AlbedoIdx;
        Updated.NormalBindlessIndex = NormalIdx;
        Updated.OrmBindlessIndex = OrmIdx;
        Updated.EmissiveBindlessIndex = EmissiveIdx;
        Updated.CustomBindlessIndex = CustomIdx;
        Updated.ShadingModel = static_cast<u32>(Desc.ShadingModel);
        Updated.MaterialFlags =
            (Desc.AlphaMode == asset::MaterialAlphaMode::Mask ? interop::MaterialFlagAlphaMask : 0u) |
            (Desc.DoubleSided != 0 ? interop::MaterialFlagDoubleSided : 0u) |
            (Desc.AlphaMode == asset::MaterialAlphaMode::Blend ? interop::MaterialFlagAlphaBlend : 0u);
        Updated.PartRole = static_cast<u32>(Desc.PartRole);
        const auto ToVec4 = [](const std::array<f32, 4>& Src) {
            return core::Vec4{Src[0], Src[1], Src[2], Src[3]};
        };
        Updated.CustomParams = ToVec4(Desc.CustomParams);
        Updated.ToonParams = ToVec4(Desc.ToonParams);
        Updated.ShadeColorFactor = ToVec4(Desc.ShadeColorFactor);
        Updated.OutlineColor = ToVec4(Desc.OutlineColor);
        Updated.RampBindlessIndex = RampIdx;
        Updated.FaceSdfBindlessIndex = FaceSdfIdx;
        Updated.MatCapBindlessIndex = MatCapIdx;
        Updated.ToonFlags = Desc.ToonFlags;

        GpuMaterialData& Dst = MaterialCpuTable[Entry.MaterialSlotIndex];
        if (Dst != Updated) {
            Dst = Updated;
            MaterialsDirty = true;
        }

        return Entry.MaterialSlotIndex;
    }
};

GpuAssetCache::GpuAssetCache()
    : Impl(std::make_unique<ImplState>()) {}

GpuAssetCache::~GpuAssetCache() {
    try {
        Shutdown();
    } catch (...) {
        std::fputs("[ERROR][GpuAssetCache] Exception during destructor Shutdown\n", stderr);
    }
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
        rhi::BufferDesc{
            .SizeBytes = static_cast<u64>(ImplState::InitialMaxVertices) * sizeof(asset::PbrStaticVertex),
            .Usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::StagingSrc | rhi::BufferUsage::ShaderDeviceAddress,
            .Memory = rhi::MemoryUsage::GpuOnly,
            .DebugName = "GlobalPbrVertexArena",
        }
    );
    Impl->ExtraVertexBuffer = InDevice.CreateBuffer(
        rhi::BufferDesc{
            .SizeBytes = static_cast<u64>(ImplState::InitialMaxExtraVertices) * sizeof(asset::ExtraMeshVertex),
            .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::StagingSrc | rhi::BufferUsage::ShaderDeviceAddress,
            .Memory = rhi::MemoryUsage::GpuOnly,
            .DebugName = "GlobalExtraVertexArena",
        }
    );
    Impl->SkinVertexBuffer = InDevice.CreateBuffer(
        rhi::BufferDesc{
            .SizeBytes = static_cast<u64>(ImplState::InitialMaxSkinVertices) * sizeof(asset::SkinnedVertexBinary),
            .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::StagingSrc | rhi::BufferUsage::ShaderDeviceAddress,
            .Memory = rhi::MemoryUsage::GpuOnly,
            .DebugName = "GlobalSkinVertexArena",
        }
    );
    Impl->MorphDeltaBuffer = InDevice.CreateBuffer(
        rhi::BufferDesc{
            .SizeBytes = static_cast<u64>(ImplState::InitialMaxMorphDeltas) * sizeof(asset::MorphDeltaVertexBinary),
            .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::StagingSrc | rhi::BufferUsage::ShaderDeviceAddress,
            .Memory = rhi::MemoryUsage::GpuOnly,
            .DebugName = "GlobalMorphDeltaArena",
        }
    );
    Impl->IndexBuffer = InDevice.CreateBuffer(
        rhi::BufferDesc{
            .SizeBytes = static_cast<u64>(ImplState::InitialMaxIndices) * sizeof(u32),
            .Usage = rhi::BufferUsage::Index | rhi::BufferUsage::StagingSrc | rhi::BufferUsage::ShaderDeviceAddress,
            .Memory = rhi::MemoryUsage::GpuOnly,
            .DebugName = "GlobalPbrIndexArena",
        }
    );
    Impl->MaterialBuffer = InDevice.CreateBuffer(
        rhi::BufferDesc{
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

    Impl->ExtraVertexBindlessIndex = InDevice.RegisterBindlessStorageBuffer(Impl->ExtraVertexBuffer);
    Impl->SkinVertexBindlessIndex = InDevice.RegisterBindlessStorageBuffer(Impl->SkinVertexBuffer);
    Impl->MorphDeltaBindlessIndex = InDevice.RegisterBindlessStorageBuffer(Impl->MorphDeltaBuffer);
    Impl->MaterialBindlessIndex = InDevice.RegisterBindlessStorageBuffer(Impl->MaterialBuffer);

    auto Make1x1Texture =
        [&](std::array<u8, 4> Rgba, rhi::Format Fmt, const char* Name, u32& OutBindless) -> rhi::TextureHandle {
        const rhi::TextureHandle Tex = InDevice.CreateTexture(
            rhi::TextureDesc{
                .Width = 1,
                .Height = 1,
                .PixelFormat = Fmt,
                .Usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst,
                .DebugName = Name,
            }
        );
        if (!Tex.IsValid() ||
            !InDevice.UploadTextureData(Tex, Rgba.data(), Rgba.size(), rhi::ResourceState::ShaderRead)) {
            return {};
        }
        OutBindless = InDevice.RegisterBindlessTexture(Tex, MaterialSampler);
        return Tex;
    };

    Impl->DefaultWhiteTex =
        Make1x1Texture({255, 255, 255, 255}, rhi::Format::RGBA8Srgb, "DefaultWhiteTex", Impl->DefaultWhiteBindless);
    Impl->DefaultBlackTex =
        Make1x1Texture({0, 0, 0, 255}, rhi::Format::RGBA8Srgb, "DefaultBlackTex", Impl->DefaultBlackBindless);
    Impl->DefaultFlatNormalTex = Make1x1Texture(
        {128, 128, 255, 255},
        rhi::Format::RGBA8Unorm,
        "DefaultFlatNormalTex",
        Impl->DefaultFlatNormalBindless
    );
    // Default ORM: R=Occlusion(1.0), G=Roughness(1.0), B=Metallic(1.0) so scalar factors multiply.
    Impl->DefaultOrmTex =
        Make1x1Texture({255, 255, 255, 255}, rhi::Format::RGBA8Unorm, "DefaultOrmTex", Impl->DefaultOrmBindless);

    // Built-in checker: 8x8 squares per UV unit. It needs a full mip chain, or the anisotropic material
    // sampler has nothing to filter with and distant floors/walls turn into moire. 64 texels per square
    // keeps the square edges sharp up close (8 texels per square read as blurry when magnified).
    const std::vector<std::vector<u8>> CheckerMips = BuildCheckerMipChain();
    Impl->CheckerTex = InDevice.CreateTexture(
        rhi::TextureDesc{
            .Width = CheckerTextureDim,
            .Height = CheckerTextureDim,
            .MipLevels = static_cast<u32>(CheckerMips.size()),
            .PixelFormat = rhi::Format::RGBA8Srgb,
            .Usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst,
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
    if (!Impl->CheckerTex.IsValid() ||
        !InDevice.UploadTextureSubresources(Impl->CheckerTex, CheckerSlices, rhi::ResourceState::ShaderRead)) {
        Shutdown();
        return false;
    }
    Impl->CheckerBindless = InDevice.RegisterBindlessTexture(Impl->CheckerTex, MaterialSampler);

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
    Impl->DefaultSolidMaterialIdx = 0;
    Impl->MaterialCpuTable.push_back(SolidMaterial);

    GpuMaterialData CheckerMaterial = SolidMaterial;
    CheckerMaterial.AlbedoBindlessIndex = Impl->CheckerBindless;
    Impl->DefaultCheckerMaterialIdx = 1;
    Impl->MaterialCpuTable.push_back(CheckerMaterial);
    Impl->MaterialsDirty = true;

    // Upload procedural primitives (DemoCube and the built-in primitives) into the unified arena.
    const ProceduralGeometryAtlas Atlas = BuildProceduralGeometryAtlas();
    std::vector<asset::PbrStaticVertex> ProcVerts(Atlas.Vertices.size());
    for (usize Idx = 0; Idx < Atlas.Vertices.size(); ++Idx) {
        const StaticMeshVertex& Src = Atlas.Vertices[Idx];
        const core::Vec3 Normal =
            glm::length(Src.Normal) > 1e-5f ? glm::normalize(Src.Normal) : core::Vec3{0.0f, 1.0f, 0.0f};
        const core::Vec3 Axis =
            (std::abs(Normal.y) < 0.99f) ? core::Vec3{0.0f, 1.0f, 0.0f} : core::Vec3{1.0f, 0.0f, 0.0f};
        const core::Vec3 Tan = glm::normalize(glm::cross(Axis, Normal));
        ProcVerts[Idx].Position = {Src.Position.x, Src.Position.y, Src.Position.z};
        ProcVerts[Idx].Normal = {Normal.x, Normal.y, Normal.z};
        ProcVerts[Idx].Tangent = {Tan.x, Tan.y, Tan.z, 1.0f};
        ProcVerts[Idx].Uv0 = {Src.Uv.x, Src.Uv.y};
    }

    u32 ProcVtxOff = 0;
    u32 ProcIdxOff = 0;
    (void)Impl->VertexArena.Allocate(static_cast<u32>(ProcVerts.size()), ProcVtxOff);
    (void)Impl->IndexArena.Allocate(static_cast<u32>(Atlas.Indices.size()), ProcIdxOff);

    if (!InDevice.UploadBufferData(
            Impl->VertexBuffer,
            ProcVerts.data(),
            ProcVerts.size() * sizeof(asset::PbrStaticVertex),
            static_cast<usize>(ProcVtxOff) * sizeof(asset::PbrStaticVertex)
        ) ||
        !InDevice.UploadBufferData(
            Impl->IndexBuffer,
            Atlas.Indices.data(),
            Atlas.Indices.size() * sizeof(u32),
            static_cast<usize>(ProcIdxOff) * sizeof(u32)
        )) {
        Shutdown();
        return false;
    }

    // Bounding sphere radius per RenderMeshKind, with a little slack:
    // DemoCube, Box, Sphere, Plane, Capsule, Cylinder, Cone, Ramp.
    constexpr std::array<f32, RenderMeshKindCount> ProcRadii = {1.45f, 0.9f, 0.6f, 0.75f, 1.05f, 0.75f, 0.75f, 0.9f};
    for (usize KindIdx = 0; KindIdx < RenderMeshKindCount; ++KindIdx) {
        const MeshSlice& Slice = Atlas.Slices[KindIdx];
        GpuSubmeshDrawSlice ProcSlice{
            .FirstIndex = ProcIdxOff + Slice.FirstIndex,
            .IndexCount = Slice.IndexCount,
            .BaseVertex = static_cast<i32>(ProcVtxOff) + Slice.VertexOffset,
            .ExtraVertexBase = 0,
            .MaterialIndex = Impl->DefaultCheckerMaterialIdx,
            .VertexFlags = 0,
            .LodCount = 1,
            .LocalSphereCenter = core::Vec3{0.0f, 0.0f, 0.0f},
            .LocalSphereRadius = ProcRadii[KindIdx],
        };
        ProcSlice.Lods[0] = GpuLodDrawRange{
            .FirstIndex = ProcSlice.FirstIndex,
            .IndexCount = ProcSlice.IndexCount,
            .ScreenError = 0.0f,
        };
        Impl->ProceduralSlices[KindIdx] = ProcSlice;
    }

    Impl->Initialized = true;
    SyncMaterialBuffer();
    return true;
}

void GpuAssetCache::Shutdown() {
    if (!Impl || !Impl->Initialized) {
        return;
    }

    rhi::Device& Dev = *Impl->Device;
    for (auto& [Key, Entry] : Impl->TexturesByPath) {
        if (Entry.BindlessIndex != rhi::Device::InvalidBindlessIndex) {
            if (Entry.IsCubemap) {
                Dev.UnregisterBindlessCubemap(Entry.BindlessIndex);
            } else {
                Dev.UnregisterBindlessTexture(Entry.BindlessIndex);
            }
        }
        if (Entry.GpuTexture.IsValid()) {
            Dev.DestroyTexture(Entry.GpuTexture);
        }
    }
    Impl->TexturesByPath.clear();
    Impl->MaterialsByPath.clear();
    Impl->FreeMaterialSlots.clear();
    Impl->MeshesByPath.clear();
    Impl->PendingArenaFrees.clear();

    auto CleanupDefaultTex = [&](rhi::TextureHandle& Tex, u32& Bindless) {
        if (Bindless != rhi::Device::InvalidBindlessIndex) {
            Dev.UnregisterBindlessTexture(Bindless);
            Bindless = rhi::Device::InvalidBindlessIndex;
        }
        if (Tex.IsValid()) {
            Dev.DestroyTexture(Tex);
            Tex = {};
        }
    };

    CleanupDefaultTex(Impl->DefaultWhiteTex, Impl->DefaultWhiteBindless);
    CleanupDefaultTex(Impl->DefaultBlackTex, Impl->DefaultBlackBindless);
    CleanupDefaultTex(Impl->DefaultFlatNormalTex, Impl->DefaultFlatNormalBindless);
    CleanupDefaultTex(Impl->DefaultOrmTex, Impl->DefaultOrmBindless);
    CleanupDefaultTex(Impl->CheckerTex, Impl->CheckerBindless);

    if (Impl->ExtraVertexBindlessIndex != rhi::Device::InvalidBindlessIndex) {
        Dev.UnregisterBindlessStorageBuffer(Impl->ExtraVertexBindlessIndex);
        Impl->ExtraVertexBindlessIndex = rhi::Device::InvalidBindlessIndex;
    }
    if (Impl->SkinVertexBindlessIndex != rhi::Device::InvalidBindlessIndex) {
        Dev.UnregisterBindlessStorageBuffer(Impl->SkinVertexBindlessIndex);
        Impl->SkinVertexBindlessIndex = rhi::Device::InvalidBindlessIndex;
    }
    if (Impl->MorphDeltaBindlessIndex != rhi::Device::InvalidBindlessIndex) {
        Dev.UnregisterBindlessStorageBuffer(Impl->MorphDeltaBindlessIndex);
        Impl->MorphDeltaBindlessIndex = rhi::Device::InvalidBindlessIndex;
    }
    if (Impl->MaterialBindlessIndex != rhi::Device::InvalidBindlessIndex) {
        Dev.UnregisterBindlessStorageBuffer(Impl->MaterialBindlessIndex);
        Impl->MaterialBindlessIndex = rhi::Device::InvalidBindlessIndex;
    }

    Dev.DestroyBuffer(Impl->VertexBuffer);
    Dev.DestroyBuffer(Impl->ExtraVertexBuffer);
    Dev.DestroyBuffer(Impl->SkinVertexBuffer);
    Dev.DestroyBuffer(Impl->MorphDeltaBuffer);
    Dev.DestroyBuffer(Impl->IndexBuffer);
    Dev.DestroyBuffer(Impl->MaterialBuffer);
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

void GpuAssetCache::SetUploadBudgetBytes(usize BytesPerFrame) noexcept {
    if (Impl) {
        Impl->MaxUploadBytesPerFrame = std::max<usize>(65536u, BytesPerFrame);
    }
}

GpuSubmeshDrawSlice GpuAssetCache::GetProceduralSlice(RenderMeshKind Kind, bool UseCheckerboard) const noexcept {
    const auto Idx = static_cast<usize>(Kind);
    GpuSubmeshDrawSlice Slice = Impl->ProceduralSlices[Idx < RenderMeshKindCount ? Idx : 0u];
    Slice.MaterialIndex = UseCheckerboard ? Impl->DefaultCheckerMaterialIdx : Impl->DefaultSolidMaterialIdx;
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
    if (!MeshEntry.CpuHandle.IsValid() || Assets.GetMeshState(MeshEntry.CpuHandle) == asset::AssetLoadState::Unloaded) {
        MeshEntry.CpuHandle = WaitIfLoading ? Assets.LoadMeshSync(Key) : Assets.RequestMeshAsync(Key);
    } else if (WaitIfLoading && Assets.GetMeshState(MeshEntry.CpuHandle) == asset::AssetLoadState::Loading) {
        Assets.WaitAllPending();
    }

    if (!MeshEntry.Uploaded) {
        const asset::MeshAssetPtr CpuMesh = Assets.GetMesh(MeshEntry.CpuHandle);
        if (!CpuMesh || CpuMesh->Vertices.empty() || CpuMesh->Indices.empty()) {
            return false;
        }

        const usize VtxBytes = CpuMesh->Vertices.size() * sizeof(asset::PbrStaticVertex);
        const usize IdxBytes = CpuMesh->Indices.size() * sizeof(u32);
        const usize ExtraBytes =
            CpuMesh->HasExtraAttributes() ? (CpuMesh->ExtraVertices.size() * sizeof(asset::ExtraMeshVertex)) : 0u;
        const usize SkinBytes =
            CpuMesh->HasSkinning() ? (CpuMesh->SkinVertices.size() * sizeof(asset::SkinnedVertexBinary)) : 0u;
        const usize MorphBytes =
            CpuMesh->HasMorphTargets() ? (CpuMesh->MorphDeltas.size() * sizeof(asset::MorphDeltaVertexBinary)) : 0u;
        const usize TotalMeshBytes = VtxBytes + IdxBytes + ExtraBytes + SkinBytes + MorphBytes;

        if (!Impl->CanAffordUpload(TotalMeshBytes, WaitIfLoading)) {
            return false;
        }

        const auto NeedVerts = static_cast<u32>(CpuMesh->Vertices.size());
        const auto NeedIndices = static_cast<u32>(CpuMesh->Indices.size());
        const auto NeedMorphDeltas = static_cast<u32>(CpuMesh->MorphDeltas.size());

        u32 VtxOffset = 0;
        u32 IdxOffset = 0;
        u32 ExtraOffset = 0;
        u32 SkinOffset = 0;
        u32 MorphOffset = 0;
        bool HasVtxAlloc = false;
        bool HasIdxAlloc = false;
        bool HasExtraAlloc = false;
        bool HasSkinAlloc = false;
        bool HasMorphAlloc = false;
        bool UploadCommitted = false;

        struct ArenaRollbackGuard {
            ImplState* State = nullptr;
            u32 VtxOff = 0;
            u32 VtxCnt = 0;
            u32 IdxOff = 0;
            u32 IdxCnt = 0;
            u32 ExtraOff = 0;
            u32 ExtraCnt = 0;
            u32 SkinOff = 0;
            u32 SkinCnt = 0;
            u32 MorphOff = 0;
            u32 MorphCnt = 0;
            bool* HasVtx = nullptr;
            bool* HasIdx = nullptr;
            bool* HasExtra = nullptr;
            bool* HasSkin = nullptr;
            bool* HasMorph = nullptr;
            bool* Committed = nullptr;

            ~ArenaRollbackGuard() noexcept {
                if ((Committed != nullptr && *Committed) || State == nullptr) {
                    return;
                }
                if (HasMorph != nullptr && *HasMorph) {
                    State->MorphArena.Free(MorphOff, MorphCnt);
                }
                if (HasSkin != nullptr && *HasSkin) {
                    State->SkinArena.Free(SkinOff, SkinCnt);
                }
                if (HasExtra != nullptr && *HasExtra) {
                    State->ExtraArena.Free(ExtraOff, ExtraCnt);
                }
                if (HasIdx != nullptr && *HasIdx) {
                    State->IndexArena.Free(IdxOff, IdxCnt);
                }
                if (HasVtx != nullptr && *HasVtx) {
                    State->VertexArena.Free(VtxOff, VtxCnt);
                }
            }
        };

        ArenaRollbackGuard Rollback{
            .State = Impl.get(),
            .VtxCnt = NeedVerts,
            .IdxCnt = NeedIndices,
            .ExtraCnt = NeedVerts,
            .SkinCnt = NeedVerts,
            .MorphCnt = NeedMorphDeltas,
            .HasVtx = &HasVtxAlloc,
            .HasIdx = &HasIdxAlloc,
            .HasExtra = &HasExtraAlloc,
            .HasSkin = &HasSkinAlloc,
            .HasMorph = &HasMorphAlloc,
            .Committed = &UploadCommitted,
        };

        if (!Impl->VertexArena.Allocate(NeedVerts, VtxOffset)) {
            u32 NewCap = 0u;
            if (!Impl->ComputeGrownArenaCapacity(
                    Impl->VertexArena.GetCapacity(),
                    Impl->VertexArena.GetHighWaterMark(),
                    NeedVerts,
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
                    rhi::BufferUsage::Vertex | rhi::BufferUsage::ShaderDeviceAddress,
                    rhi::ResourceState::VertexAndIndexBuffer,
                    "GlobalPbrVertexArena",
                    nullptr
                )) {
                return false;
            }
            Impl->VertexArena.GrowCapacity(NewCap);
            if (!Impl->VertexArena.Allocate(NeedVerts, VtxOffset)) {
                return false;
            }
        }
        Rollback.VtxOff = VtxOffset;
        HasVtxAlloc = true;

        if (!Impl->IndexArena.Allocate(NeedIndices, IdxOffset)) {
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
                    rhi::BufferUsage::Index | rhi::BufferUsage::ShaderDeviceAddress,
                    rhi::ResourceState::VertexAndIndexBuffer,
                    "GlobalPbrIndexArena",
                    nullptr
                )) {
                return false;
            }
            Impl->IndexArena.GrowCapacity(NewCap);
            if (!Impl->IndexArena.Allocate(NeedIndices, IdxOffset)) {
                return false;
            }
        }
        Rollback.IdxOff = IdxOffset;
        HasIdxAlloc = true;

        if (CpuMesh->HasExtraAttributes()) {
            if (!Impl->ExtraArena.Allocate(NeedVerts, ExtraOffset)) {
                u32 NewCap = 0u;
                if (!Impl->ComputeGrownArenaCapacity(
                        Impl->ExtraArena.GetCapacity(),
                        Impl->ExtraArena.GetHighWaterMark(),
                        NeedVerts,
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
                if (!Impl->ExtraArena.Allocate(NeedVerts, ExtraOffset)) {
                    return false;
                }
            }
            Rollback.ExtraOff = ExtraOffset;
            HasExtraAlloc = true;
        }

        if (CpuMesh->HasSkinning()) {
            if (!Impl->SkinArena.Allocate(NeedVerts, SkinOffset)) {
                u32 NewCap = 0u;
                if (!Impl->ComputeGrownArenaCapacity(
                        Impl->SkinArena.GetCapacity(),
                        Impl->SkinArena.GetHighWaterMark(),
                        NeedVerts,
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
                if (!Impl->SkinArena.Allocate(NeedVerts, SkinOffset)) {
                    return false;
                }
            }
            Rollback.SkinOff = SkinOffset;
            HasSkinAlloc = true;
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
            Rollback.MorphOff = MorphOffset;
            HasMorphAlloc = true;
        }

        if (!Impl->Device->UploadBufferData(
                Impl->VertexBuffer,
                CpuMesh->Vertices.data(),
                VtxBytes,
                static_cast<usize>(VtxOffset) * sizeof(asset::PbrStaticVertex)
            ) ||
            !Impl->Device->UploadBufferData(
                Impl->IndexBuffer,
                CpuMesh->Indices.data(),
                IdxBytes,
                static_cast<usize>(IdxOffset) * sizeof(u32)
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

        MeshEntry.VertexOffset = VtxOffset;
        MeshEntry.VertexCount = NeedVerts;
        MeshEntry.ExtraOffset = ExtraOffset;
        MeshEntry.ExtraCount = CpuMesh->HasExtraAttributes() ? NeedVerts : 0u;
        MeshEntry.SkinOffset = SkinOffset;
        MeshEntry.SkinCount = CpuMesh->HasSkinning() ? NeedVerts : 0u;
        MeshEntry.MorphOffset = MorphOffset;
        MeshEntry.MorphCount = CpuMesh->HasMorphTargets() ? NeedMorphDeltas : 0u;
        MeshEntry.IndexOffset = IdxOffset;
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

        for (const asset::SubmeshBinaryDesc& Sub : CpuMesh->Submeshes) {
            GpuSubmeshDrawSlice Slice{};
            Slice.FirstIndex = IdxOffset + Sub.Lods[0].FirstIndex;
            Slice.IndexCount = Sub.Lods[0].IndexCount;
            Slice.BaseVertex = static_cast<i32>(VtxOffset + Sub.BaseVertex);
            Slice.ExtraVertexBase = ExtraOffset + Sub.BaseVertex;
            Slice.SkinVertexBase = SkinOffset + Sub.BaseVertex;
            Slice.MorphDeltaBase = MorphOffset + Sub.BaseVertex;
            Slice.MorphVertexStride = NeedVerts;
            Slice.MorphTargetCount = CpuMesh->HasMorphTargets() ? CpuMesh->Header.MorphTargetCount : 0u;
            Slice.MaterialIndex = Sub.MaterialSlot;
            Slice.VertexFlags = CpuMesh->Header.VertexFlags;
            Slice.LodCount = std::clamp(Sub.LodCount, 1u, 4u);
            for (u32 LodIdx = 0; LodIdx < 4u; ++LodIdx) {
                const u32 SrcLod = std::min(LodIdx, Slice.LodCount - 1u);
                Slice.Lods[LodIdx] = GpuLodDrawRange{
                    .FirstIndex = IdxOffset + Sub.Lods[SrcLod].FirstIndex,
                    .IndexCount = Sub.Lods[SrcLod].IndexCount,
                    .ScreenError = Sub.Lods[SrcLod].ScreenError,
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

    u32 Evicted = 0;
    rhi::Device& Dev = *Impl->Device;

    for (auto It = Impl->MeshesByPath.begin(); It != Impl->MeshesByPath.end();) {
        if (Assets.GetMeshState(It->second.CpuHandle) == asset::AssetLoadState::Unloaded) {
            if (It->second.Uploaded) {
                const u64 RetireVal = Dev.GetSafeRetireTimelineValue();
                if (Dev.GetCompletedTimelineValue() >= RetireVal) {
                    Impl->VertexArena.Free(It->second.VertexOffset, It->second.VertexCount);
                    Impl->IndexArena.Free(It->second.IndexOffset, It->second.IndexCount);
                    if (It->second.ExtraCount > 0) {
                        Impl->ExtraArena.Free(It->second.ExtraOffset, It->second.ExtraCount);
                    }
                    if (It->second.SkinCount > 0) {
                        Impl->SkinArena.Free(It->second.SkinOffset, It->second.SkinCount);
                    }
                    if (It->second.MorphCount > 0) {
                        Impl->MorphArena.Free(It->second.MorphOffset, It->second.MorphCount);
                    }
                } else {
                    Impl->PendingArenaFrees.push_back(
                        DeferredArenaFreeEntry{
                            .RetireTimelineValue = RetireVal,
                            .VertexOffset = It->second.VertexOffset,
                            .VertexCount = It->second.VertexCount,
                            .IndexOffset = It->second.IndexOffset,
                            .IndexCount = It->second.IndexCount,
                            .ExtraOffset = It->second.ExtraOffset,
                            .ExtraCount = It->second.ExtraCount,
                            .SkinOffset = It->second.SkinOffset,
                            .SkinCount = It->second.SkinCount,
                            .MorphOffset = It->second.MorphOffset,
                            .MorphCount = It->second.MorphCount,
                        }
                    );
                }
            }
            It = Impl->MeshesByPath.erase(It);
            ++Evicted;
        } else {
            ++It;
        }
    }

    for (auto It = Impl->MaterialsByPath.begin(); It != Impl->MaterialsByPath.end();) {
        if (Assets.GetMaterialState(It->second.CpuHandle) == asset::AssetLoadState::Unloaded) {
            const u32 SlotIdx = It->second.MaterialSlotIndex;
            if (SlotIdx >= 2u && SlotIdx < Impl->MaterialCpuTable.size()) {
                Impl->MaterialCpuTable[SlotIdx] = Impl->MaterialCpuTable[0];
                Impl->FreeMaterialSlots.push_back(SlotIdx);
                Impl->MaterialsDirty = true;
            }
            It = Impl->MaterialsByPath.erase(It);
            ++Evicted;
        } else {
            ++It;
        }
    }

    for (auto It = Impl->TexturesByPath.begin(); It != Impl->TexturesByPath.end();) {
        if (Assets.GetTextureState(It->second.CpuHandle) == asset::AssetLoadState::Unloaded) {
            if (It->second.BindlessIndex != rhi::Device::InvalidBindlessIndex) {
                if (It->second.IsCubemap) {
                    Dev.UnregisterBindlessCubemap(It->second.BindlessIndex);
                } else {
                    Dev.UnregisterBindlessTexture(It->second.BindlessIndex);
                }
            }
            if (It->second.GpuTexture.IsValid()) {
                Dev.DestroyTexture(It->second.GpuTexture);
            }
            It = Impl->TexturesByPath.erase(It);
            ++Evicted;
        } else {
            ++It;
        }
    }

    return Evicted;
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

u32 GpuAssetCache::GetDefaultWhiteBindlessIndex() const noexcept {
    return Impl ? Impl->DefaultWhiteBindless : rhi::Device::InvalidBindlessIndex;
}

u32 GpuAssetCache::GetDefaultFlatNormalBindlessIndex() const noexcept {
    return Impl ? Impl->DefaultFlatNormalBindless : rhi::Device::InvalidBindlessIndex;
}

u32 GpuAssetCache::GetDefaultOrmBindlessIndex() const noexcept {
    return Impl ? Impl->DefaultOrmBindless : rhi::Device::InvalidBindlessIndex;
}

u32 GpuAssetCache::GetCheckerBindlessIndex() const noexcept {
    return Impl ? Impl->CheckerBindless : rhi::Device::InvalidBindlessIndex;
}

usize GpuAssetCache::GetLastFrameUploadedBytes() const noexcept {
    return Impl ? Impl->LastFrameUploadedBytes : 0u;
}

nlohmann::json GpuAssetCache::Inspect() const {
    if (!Impl) {
        return nlohmann::json{{"subsystem", "plana::render::GpuAssetCache"}, {"initialized", false}};
    }
    return nlohmann::json{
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
