#include "plana/render/GpuAssetCache.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <nlohmann/json.hpp>
#include <unordered_map>

#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/render/ProceduralGeometry.h"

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

struct RangeBlock {
    u32 Offset = 0;
    u32 Count = 0;
};

class LinearWithFreeListAllocator {
public:
    void Reset(u32 CapacityElements) {
        Capacity = CapacityElements;
        Used = 0;
        FreeBlocks.clear();
    }

    bool Allocate(u32 Count, u32& OutOffset) {
        if (Count == 0) {
            OutOffset = 0;
            return true;
        }
        for (usize Idx = 0; Idx < FreeBlocks.size(); ++Idx) {
            if (FreeBlocks[Idx].Count >= Count) {
                OutOffset = FreeBlocks[Idx].Offset;
                if (FreeBlocks[Idx].Count == Count) {
                    FreeBlocks.erase(FreeBlocks.begin() + static_cast<std::ptrdiff_t>(Idx));
                } else {
                    FreeBlocks[Idx].Offset += Count;
                    FreeBlocks[Idx].Count -= Count;
                }
                return true;
            }
        }
        if (Used + Count > Capacity) {
            return false;
        }
        OutOffset = Used;
        Used += Count;
        return true;
    }

    void Free(u32 Offset, u32 Count) {
        if (Count == 0) {
            return;
        }
        const auto InsertPos = std::ranges::lower_bound(
            FreeBlocks, Offset, {}, [](const RangeBlock& Block) { return Block.Offset; });
        FreeBlocks.insert(InsertPos, RangeBlock{.Offset = Offset, .Count = Count});

        // Coalesce adjacent or overlapping free blocks to eliminate arena fragmentation.
        usize WriteIdx = 0;
        for (usize ReadIdx = 1; ReadIdx < FreeBlocks.size(); ++ReadIdx) {
            RangeBlock& Prev = FreeBlocks[WriteIdx];
            const RangeBlock& Curr = FreeBlocks[ReadIdx];
            if (Prev.Offset + Prev.Count >= Curr.Offset) {
                const u32 MergedEnd = std::max(Prev.Offset + Prev.Count, Curr.Offset + Curr.Count);
                Prev.Count = MergedEnd - Prev.Offset;
            } else {
                ++WriteIdx;
                FreeBlocks[WriteIdx] = Curr;
            }
        }
        FreeBlocks.resize(WriteIdx + 1u);

        // Reclaim tail block back into linear high-water mark when possible.
        if (!FreeBlocks.empty()) {
            const RangeBlock& Tail = FreeBlocks.back();
            if (Tail.Offset + Tail.Count == Used) {
                Used = Tail.Offset;
                FreeBlocks.pop_back();
            }
        }
    }

    void GrowCapacity(u32 NewCapacity) noexcept { Capacity = std::max(Capacity, NewCapacity); }

    [[nodiscard]] u32 GetCapacity() const noexcept { return Capacity; }
    [[nodiscard]] u32 GetHighWaterMark() const noexcept { return Used; }

private:
    u32 Capacity = 0;
    u32 Used = 0;
    std::vector<RangeBlock> FreeBlocks;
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
};

struct CachedGpuMaterial {
    asset::MaterialAssetHandle CpuHandle{};
    u32 MaterialSlotIndex = 0;
    std::string AlbedoPath;
    std::string NormalPath;
    std::string OrmPath;
    std::string EmissivePath;
    std::string CustomPath;
    bool FullyResolved = false;
};

struct CachedGpuMesh {
    asset::MeshAssetHandle CpuHandle{};
    u32 VertexOffset = 0;
    u32 VertexCount = 0;
    u32 ExtraOffset = 0;
    u32 ExtraCount = 0;
    u32 IndexOffset = 0;
    u32 IndexCount = 0;
    std::vector<GpuSubmeshDrawSlice> Submeshes;
    std::vector<std::string> MaterialSlotPaths;
    bool Uploaded = false;
};

}  // namespace

struct GpuAssetCache::ImplState {
    static constexpr u32 InitialMaxVertices = 262144;
    static constexpr u32 InitialMaxExtraVertices = 65536;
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
    rhi::BufferHandle IndexBuffer{};
    rhi::BufferHandle MaterialBuffer{};
    u32 ExtraVertexBindlessIndex = rhi::Device::InvalidBindlessIndex;
    u32 MaterialBindlessIndex = rhi::Device::InvalidBindlessIndex;

    LinearWithFreeListAllocator VertexArena;
    LinearWithFreeListAllocator ExtraArena;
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

    std::array<GpuSubmeshDrawSlice, 4> ProceduralSlices{};
    u32 DefaultSolidMaterialIdx = 0;
    u32 DefaultCheckerMaterialIdx = 1;

    std::vector<GpuMaterialData> MaterialCpuTable;
    std::vector<u32> FreeMaterialSlots;
    bool MaterialsDirty = true;

    std::unordered_map<std::string, CachedGpuTexture> TexturesByPath;
    std::unordered_map<std::string, CachedGpuMaterial> MaterialsByPath;
    std::unordered_map<std::string, CachedGpuMesh> MeshesByPath;
    std::vector<DeferredArenaFreeEntry> PendingArenaFrees;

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
            return true;
        });
    }

    [[nodiscard]] bool CanAffordUpload(usize Bytes, bool ForceImmediate) const noexcept {
        if (ForceImmediate || FrameUploadedBytes == 0) {
            return true;
        }
        return (FrameUploadedBytes + Bytes) <= MaxUploadBytesPerFrame;
    }

    bool GrowArenaBuffer(rhi::BufferHandle& Handle, u32 OldUsedCount, u32 NewCapacityCount,
                         usize ElementBytes, rhi::BufferUsage Usage, rhi::ResourceState SteadyState,
                         const char* DebugName, u32* OptionalBindlessSlot) {
        const rhi::BufferHandle NewBuf = Device->CreateBuffer(rhi::BufferDesc{
            .SizeBytes = static_cast<u64>(NewCapacityCount) * ElementBytes,
            .Usage = Usage | rhi::BufferUsage::StagingSrc,
            .Memory = rhi::MemoryUsage::GpuOnly,
            .DebugName = DebugName,
        });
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

    u32 ResolveTextureBindless(asset::AssetManager& Assets, std::string_view LogicalPath,
                               u32 FallbackBindless, bool WaitIfLoading) {
        if (LogicalPath.empty()) {
            return FallbackBindless;
        }

        const std::string Key(LogicalPath);
        auto& Entry = TexturesByPath[Key];
        if (!Entry.CpuHandle.IsValid() ||
            Assets.GetTextureState(Entry.CpuHandle) == asset::AssetLoadState::Unloaded) {
            Entry.CpuHandle =
                WaitIfLoading ? Assets.LoadTextureSync(Key) : Assets.RequestTextureAsync(Key);
        } else if (WaitIfLoading &&
                   Assets.GetTextureState(Entry.CpuHandle) == asset::AssetLoadState::Loading) {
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

        const rhi::TextureHandle GpuTex = Device->CreateTexture(rhi::TextureDesc{
            .Width = CpuTex->Header.Width,
            .Height = CpuTex->Header.Height,
            .MipLevels = CpuTex->Header.MipLevels,
            .ArrayLayers = std::max(1u, CpuTex->Header.ArrayLayers),
            .Dimension = CpuTex->Header.IsCubemap != 0 ? rhi::TextureDimension::TexCube
                                                       : rhi::TextureDimension::Tex2D,
            .PixelFormat = ToRhiTextureFormat(CpuTex->Header.PixelFormat),
            .Usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst,
            .DebugName = Key,
        });
        if (!GpuTex.IsValid()) {
            return FallbackBindless;
        }

        std::vector<rhi::TextureUploadSlice> Slices;
        Slices.reserve(CpuTex->Mips.size());
        for (const asset::TextureMipPayload& Mip : CpuTex->Mips) {
            Slices.push_back(rhi::TextureUploadSlice{
                .MipLevel = Mip.MipLevel,
                .ArrayLayer = Mip.ArrayLayer,
                .Pixels = Mip.Pixels.data(),
                .SizeBytes = Mip.Pixels.size(),
            });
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

    u32 ResolveMaterialIndex(asset::AssetManager& Assets, std::string_view MaterialPath,
                             bool WaitIfLoading) {
        if (MaterialPath.empty()) {
            return DefaultSolidMaterialIdx;
        }

        const std::string Key(MaterialPath);
        auto It = MaterialsByPath.find(Key);
        if (It == MaterialsByPath.end()) {
            if (FreeMaterialSlots.empty() && MaterialCpuTable.size() >= MaxMaterials) {
                return DefaultSolidMaterialIdx;
            }
            CachedGpuMaterial NewMat{};
            NewMat.CpuHandle =
                WaitIfLoading ? Assets.LoadMaterialSync(Key) : Assets.RequestMaterialAsync(Key);

            GpuMaterialData Placeholder{};
            Placeholder.AlbedoBindlessIndex = DefaultWhiteBindless;
            Placeholder.NormalBindlessIndex = DefaultFlatNormalBindless;
            Placeholder.OrmBindlessIndex = DefaultOrmBindless;
            Placeholder.EmissiveBindlessIndex = DefaultBlackBindless;
            Placeholder.CustomBindlessIndex = DefaultWhiteBindless;

            if (!FreeMaterialSlots.empty()) {
                NewMat.MaterialSlotIndex = FreeMaterialSlots.back();
                FreeMaterialSlots.pop_back();
                MaterialCpuTable[NewMat.MaterialSlotIndex] = Placeholder;
            } else {
                NewMat.MaterialSlotIndex = static_cast<u32>(MaterialCpuTable.size());
                MaterialCpuTable.push_back(Placeholder);
            }
            MaterialsDirty = true;

            It = MaterialsByPath.emplace(Key, std::move(NewMat)).first;
        } else if (!It->second.CpuHandle.IsValid() ||
                   Assets.GetMaterialState(It->second.CpuHandle) ==
                       asset::AssetLoadState::Unloaded) {
            It->second.CpuHandle =
                WaitIfLoading ? Assets.LoadMaterialSync(Key) : Assets.RequestMaterialAsync(Key);
        } else if (WaitIfLoading && Assets.GetMaterialState(It->second.CpuHandle) ==
                                        asset::AssetLoadState::Loading) {
            Assets.WaitAllPending();
        }

        CachedGpuMaterial& Entry = It->second;
        const asset::MaterialAssetPtr CpuMat = Assets.GetMaterial(Entry.CpuHandle);
        if (!CpuMat) {
            return Entry.MaterialSlotIndex;
        }

        Entry.AlbedoPath = CpuMat->AlbedoTexturePath;
        Entry.NormalPath = CpuMat->NormalTexturePath;
        Entry.OrmPath = CpuMat->OrmTexturePath;
        Entry.EmissivePath = CpuMat->EmissiveTexturePath;
        Entry.CustomPath = CpuMat->CustomTexturePath;

        const u32 AlbedoIdx =
            ResolveTextureBindless(Assets, Entry.AlbedoPath, DefaultWhiteBindless, WaitIfLoading);
        const u32 NormalIdx = ResolveTextureBindless(Assets, Entry.NormalPath,
                                                     DefaultFlatNormalBindless, WaitIfLoading);
        const u32 OrmIdx =
            ResolveTextureBindless(Assets, Entry.OrmPath, DefaultOrmBindless, WaitIfLoading);
        const u32 EmissiveFallback =
            Entry.EmissivePath.empty() ? DefaultWhiteBindless : DefaultBlackBindless;
        const u32 EmissiveIdx =
            ResolveTextureBindless(Assets, Entry.EmissivePath, EmissiveFallback, WaitIfLoading);
        const u32 CustomIdx =
            ResolveTextureBindless(Assets, Entry.CustomPath, DefaultWhiteBindless, WaitIfLoading);

        GpuMaterialData Updated{};
        Updated.BaseColorFactor = core::Vec4{
            CpuMat->Desc.BaseColorFactor[0],
            CpuMat->Desc.BaseColorFactor[1],
            CpuMat->Desc.BaseColorFactor[2],
            CpuMat->Desc.BaseColorFactor[3],
        };
        Updated.EmissiveAndNormalScale = core::Vec4{
            CpuMat->Desc.EmissiveFactor[0],
            CpuMat->Desc.EmissiveFactor[1],
            CpuMat->Desc.EmissiveFactor[2],
            CpuMat->Desc.NormalScale,
        };
        Updated.PbrFactors = core::Vec4{
            CpuMat->Desc.MetallicFactor,
            std::clamp(CpuMat->Desc.RoughnessFactor, 0.045f, 1.0f),
            CpuMat->Desc.OcclusionStrength,
            CpuMat->Desc.AlphaCutoff,
        };
        Updated.AlbedoBindlessIndex = AlbedoIdx;
        Updated.NormalBindlessIndex = NormalIdx;
        Updated.OrmBindlessIndex = OrmIdx;
        Updated.EmissiveBindlessIndex = EmissiveIdx;
        Updated.CustomBindlessIndex = CustomIdx;
        Updated.ShadingModel = static_cast<u32>(CpuMat->Desc.ShadingModel);
        Updated.MaterialFlags =
            (CpuMat->Desc.AlphaMode == asset::MaterialAlphaMode::Mask ? 1u : 0u) |
            (CpuMat->Desc.DoubleSided != 0 ? 2u : 0u);
        Updated.CustomParam0 = CpuMat->Desc.CustomParams[0];

        GpuMaterialData& Dst = MaterialCpuTable[Entry.MaterialSlotIndex];
        if (Dst != Updated) {
            Dst = Updated;
            MaterialsDirty = true;
        }

        return Entry.MaterialSlotIndex;
    }
};

GpuAssetCache::GpuAssetCache() : Impl(std::make_unique<ImplState>()) {}

GpuAssetCache::~GpuAssetCache() {
    try {
        Shutdown();
    } catch (...) {
        std::fputs("[ERROR][GpuAssetCache] Exception during destructor Shutdown\n", stderr);
    }
}

bool GpuAssetCache::Initialize(rhi::Device& InDevice, rhi::SamplerHandle MaterialSampler,
                               usize MaxUploadBytesPerFrame) {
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
    Impl->IndexArena.Reset(ImplState::InitialMaxIndices);

    Impl->VertexBuffer = InDevice.CreateBuffer(rhi::BufferDesc{
        .SizeBytes =
            static_cast<u64>(ImplState::InitialMaxVertices) * sizeof(asset::PbrStaticVertex),
        .Usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::StagingSrc |
                 rhi::BufferUsage::ShaderDeviceAddress,
        .Memory = rhi::MemoryUsage::GpuOnly,
        .DebugName = "GlobalPbrVertexArena",
    });
    Impl->ExtraVertexBuffer = InDevice.CreateBuffer(rhi::BufferDesc{
        .SizeBytes =
            static_cast<u64>(ImplState::InitialMaxExtraVertices) * sizeof(asset::ExtraMeshVertex),
        .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::StagingSrc |
                 rhi::BufferUsage::ShaderDeviceAddress,
        .Memory = rhi::MemoryUsage::GpuOnly,
        .DebugName = "GlobalExtraVertexArena",
    });
    Impl->IndexBuffer = InDevice.CreateBuffer(rhi::BufferDesc{
        .SizeBytes = static_cast<u64>(ImplState::InitialMaxIndices) * sizeof(u32),
        .Usage = rhi::BufferUsage::Index | rhi::BufferUsage::StagingSrc |
                 rhi::BufferUsage::ShaderDeviceAddress,
        .Memory = rhi::MemoryUsage::GpuOnly,
        .DebugName = "GlobalPbrIndexArena",
    });
    Impl->MaterialBuffer = InDevice.CreateBuffer(rhi::BufferDesc{
        .SizeBytes = static_cast<u64>(ImplState::MaxMaterials) * sizeof(GpuMaterialData),
        .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::ShaderDeviceAddress,
        .Memory = rhi::MemoryUsage::GpuOnly,
        .DebugName = "GlobalPbrMaterialTable",
    });

    if (!Impl->VertexBuffer.IsValid() || !Impl->ExtraVertexBuffer.IsValid() ||
        !Impl->IndexBuffer.IsValid() || !Impl->MaterialBuffer.IsValid()) {
        Shutdown();
        return false;
    }

    Impl->ExtraVertexBindlessIndex =
        InDevice.RegisterBindlessStorageBuffer(Impl->ExtraVertexBuffer);
    Impl->MaterialBindlessIndex = InDevice.RegisterBindlessStorageBuffer(Impl->MaterialBuffer);

    auto Make1x1Texture = [&](std::array<u8, 4> Rgba, rhi::Format Fmt, const char* Name,
                              u32& OutBindless) -> rhi::TextureHandle {
        const rhi::TextureHandle Tex = InDevice.CreateTexture(rhi::TextureDesc{
            .Width = 1,
            .Height = 1,
            .PixelFormat = Fmt,
            .Usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst,
            .DebugName = Name,
        });
        if (!Tex.IsValid() || !InDevice.UploadTextureData(Tex, Rgba.data(), Rgba.size(),
                                                          rhi::ResourceState::ShaderRead)) {
            return {};
        }
        OutBindless = InDevice.RegisterBindlessTexture(Tex, MaterialSampler);
        return Tex;
    };

    Impl->DefaultWhiteTex = Make1x1Texture({255, 255, 255, 255}, rhi::Format::RGBA8Srgb,
                                           "DefaultWhiteTex", Impl->DefaultWhiteBindless);
    Impl->DefaultBlackTex = Make1x1Texture({0, 0, 0, 255}, rhi::Format::RGBA8Srgb,
                                           "DefaultBlackTex", Impl->DefaultBlackBindless);
    Impl->DefaultFlatNormalTex =
        Make1x1Texture({128, 128, 255, 255}, rhi::Format::RGBA8Unorm, "DefaultFlatNormalTex",
                       Impl->DefaultFlatNormalBindless);
    // Default ORM: R=Occlusion(1.0), G=Roughness(1.0), B=Metallic(1.0) so scalar factors multiply.
    Impl->DefaultOrmTex = Make1x1Texture({255, 255, 255, 255}, rhi::Format::RGBA8Unorm,
                                         "DefaultOrmTex", Impl->DefaultOrmBindless);

    constexpr u32 CheckerDim = 64;
    std::vector<u8> CheckerPixels(static_cast<usize>(CheckerDim) * CheckerDim * 4u, 255u);
    for (u32 Py = 0; Py < CheckerDim; ++Py) {
        for (u32 Px = 0; Px < CheckerDim; ++Px) {
            const bool Bright = (((Px / 8u) + (Py / 8u)) % 2u) == 0u;
            const u8 Val = Bright ? 245u : 172u;
            const usize Base = (static_cast<usize>(Py) * CheckerDim + Px) * 4u;
            CheckerPixels[Base + 0] = Val;
            CheckerPixels[Base + 1] = Val;
            CheckerPixels[Base + 2] = Val;
            CheckerPixels[Base + 3] = 255u;
        }
    }
    Impl->CheckerTex = InDevice.CreateTexture(rhi::TextureDesc{
        .Width = CheckerDim,
        .Height = CheckerDim,
        .PixelFormat = rhi::Format::RGBA8Srgb,
        .Usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst,
        .DebugName = "PbrCheckerTexture",
    });
    if (!Impl->CheckerTex.IsValid() ||
        !InDevice.UploadTextureData(Impl->CheckerTex, CheckerPixels.data(), CheckerPixels.size(),
                                    rhi::ResourceState::ShaderRead)) {
        Shutdown();
        return false;
    }
    Impl->CheckerBindless = InDevice.RegisterBindlessTexture(Impl->CheckerTex, MaterialSampler);

    // Seed built-in materials [0 = Solid Default, 1 = Checkerboard Default].
    Impl->MaterialCpuTable.clear();
    Impl->FreeMaterialSlots.clear();
    GpuMaterialData SolidMat{};
    SolidMat.PbrFactors = core::Vec4{0.05f, 0.55f, 1.0f, 0.5f};
    SolidMat.AlbedoBindlessIndex = Impl->DefaultWhiteBindless;
    SolidMat.NormalBindlessIndex = Impl->DefaultFlatNormalBindless;
    SolidMat.OrmBindlessIndex = Impl->DefaultOrmBindless;
    SolidMat.EmissiveBindlessIndex = Impl->DefaultBlackBindless;
    SolidMat.CustomBindlessIndex = Impl->DefaultWhiteBindless;
    Impl->DefaultSolidMaterialIdx = 0;
    Impl->MaterialCpuTable.push_back(SolidMat);

    GpuMaterialData CheckerMat = SolidMat;
    CheckerMat.AlbedoBindlessIndex = Impl->CheckerBindless;
    Impl->DefaultCheckerMaterialIdx = 1;
    Impl->MaterialCpuTable.push_back(CheckerMat);
    Impl->MaterialsDirty = true;

    // Upload procedural primitives (DemoCube, Box, Sphere, Plane) into the unified arena.
    const ProceduralGeometryAtlas Atlas = BuildProceduralGeometryAtlas();
    std::vector<asset::PbrStaticVertex> ProcVerts(Atlas.Vertices.size());
    for (usize Idx = 0; Idx < Atlas.Vertices.size(); ++Idx) {
        const StaticMeshVertex& Src = Atlas.Vertices[Idx];
        const core::Vec3 Norm = glm::length(Src.Normal) > 1e-5f ? glm::normalize(Src.Normal)
                                                                : core::Vec3{0.0f, 1.0f, 0.0f};
        const core::Vec3 Axis = (std::abs(Norm.y) < 0.99f) ? core::Vec3{0.0f, 1.0f, 0.0f}
                                                           : core::Vec3{1.0f, 0.0f, 0.0f};
        const core::Vec3 Tan = glm::normalize(glm::cross(Axis, Norm));
        ProcVerts[Idx].Position = {Src.Position.x, Src.Position.y, Src.Position.z};
        ProcVerts[Idx].Normal = {Norm.x, Norm.y, Norm.z};
        ProcVerts[Idx].Tangent = {Tan.x, Tan.y, Tan.z, 1.0f};
        ProcVerts[Idx].Uv0 = {Src.Uv.x, Src.Uv.y};
    }

    u32 ProcVtxOff = 0;
    u32 ProcIdxOff = 0;
    (void)Impl->VertexArena.Allocate(static_cast<u32>(ProcVerts.size()), ProcVtxOff);
    (void)Impl->IndexArena.Allocate(static_cast<u32>(Atlas.Indices.size()), ProcIdxOff);

    if (!InDevice.UploadBufferData(
            Impl->VertexBuffer, ProcVerts.data(), ProcVerts.size() * sizeof(asset::PbrStaticVertex),
            static_cast<usize>(ProcVtxOff) * sizeof(asset::PbrStaticVertex)) ||
        !InDevice.UploadBufferData(Impl->IndexBuffer, Atlas.Indices.data(),
                                   Atlas.Indices.size() * sizeof(u32),
                                   static_cast<usize>(ProcIdxOff) * sizeof(u32))) {
        Shutdown();
        return false;
    }

    constexpr std::array<f32, 4> ProcRadii = {1.45f, 0.9f, 0.6f, 0.75f};
    for (usize KindIdx = 0; KindIdx < 4u; ++KindIdx) {
        const MeshSlice& Slice = Atlas.Slices[KindIdx];
        Impl->ProceduralSlices[KindIdx] = GpuSubmeshDrawSlice{
            .FirstIndex = ProcIdxOff + Slice.FirstIndex,
            .IndexCount = Slice.IndexCount,
            .BaseVertex = static_cast<i32>(ProcVtxOff) + Slice.VertexOffset,
            .ExtraVertexBase = 0,
            .MaterialIndex = Impl->DefaultCheckerMaterialIdx,
            .VertexFlags = 0,
            .LocalSphereCenter = core::Vec3{0.0f, 0.0f, 0.0f},
            .LocalSphereRadius = ProcRadii[KindIdx],
        };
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
    if (Impl->MaterialBindlessIndex != rhi::Device::InvalidBindlessIndex) {
        Dev.UnregisterBindlessStorageBuffer(Impl->MaterialBindlessIndex);
        Impl->MaterialBindlessIndex = rhi::Device::InvalidBindlessIndex;
    }

    Dev.DestroyBuffer(Impl->VertexBuffer);
    Dev.DestroyBuffer(Impl->ExtraVertexBuffer);
    Dev.DestroyBuffer(Impl->IndexBuffer);
    Dev.DestroyBuffer(Impl->MaterialBuffer);
    Impl->VertexBuffer = {};
    Impl->ExtraVertexBuffer = {};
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

GpuSubmeshDrawSlice GpuAssetCache::GetProceduralSlice(RenderMeshKind Kind,
                                                      bool UseCheckerboard) const noexcept {
    const auto Idx = static_cast<usize>(Kind);
    GpuSubmeshDrawSlice Slice = Impl->ProceduralSlices[Idx < 4u ? Idx : 0u];
    Slice.MaterialIndex =
        UseCheckerboard ? Impl->DefaultCheckerMaterialIdx : Impl->DefaultSolidMaterialIdx;
    return Slice;
}

u32 GpuAssetCache::ResolveMaterial(asset::AssetManager& Assets, std::string_view MaterialPath,
                                   bool WaitIfLoading) {
    if (!IsInitialized()) {
        return 0u;
    }
    return Impl->ResolveMaterialIndex(Assets, MaterialPath, WaitIfLoading);
}

bool GpuAssetCache::IsMaterialDoubleSided(u32 MaterialIndex) const noexcept {
    if (!IsInitialized() || MaterialIndex >= Impl->MaterialCpuTable.size()) {
        return false;
    }
    return (Impl->MaterialCpuTable[MaterialIndex].MaterialFlags & 2u) != 0u;
}

bool GpuAssetCache::ResolveCookedMesh(asset::AssetManager& Assets, std::string_view MeshLogicalPath,
                                      std::string_view MaterialOverridePath, bool WaitIfLoading,
                                      std::vector<GpuSubmeshDrawSlice>& OutSlices) {
    PLANA_PROFILE_SCOPE("GpuAssetCache::ResolveCookedMesh");
    OutSlices.clear();
    if (!IsInitialized() || MeshLogicalPath.empty()) {
        return false;
    }

    const std::string Key(MeshLogicalPath);
    auto& MeshEntry = Impl->MeshesByPath[Key];
    if (!MeshEntry.CpuHandle.IsValid() ||
        Assets.GetMeshState(MeshEntry.CpuHandle) == asset::AssetLoadState::Unloaded) {
        MeshEntry.CpuHandle =
            WaitIfLoading ? Assets.LoadMeshSync(Key) : Assets.RequestMeshAsync(Key);
    } else if (WaitIfLoading &&
               Assets.GetMeshState(MeshEntry.CpuHandle) == asset::AssetLoadState::Loading) {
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
            CpuMesh->HasExtraAttributes()
                ? (CpuMesh->ExtraVertices.size() * sizeof(asset::ExtraMeshVertex))
                : 0u;
        const usize TotalMeshBytes = VtxBytes + IdxBytes + ExtraBytes;

        if (!Impl->CanAffordUpload(TotalMeshBytes, WaitIfLoading)) {
            return false;
        }

        const auto NeedVerts = static_cast<u32>(CpuMesh->Vertices.size());
        const auto NeedIndices = static_cast<u32>(CpuMesh->Indices.size());

        u32 VtxOffset = 0;
        if (!Impl->VertexArena.Allocate(NeedVerts, VtxOffset)) {
            const u32 NewCap = std::max(Impl->VertexArena.GetCapacity() * 2u,
                                        Impl->VertexArena.GetHighWaterMark() + NeedVerts + 65536u);
            if (!Impl->GrowArenaBuffer(
                    Impl->VertexBuffer, Impl->VertexArena.GetHighWaterMark(), NewCap,
                    sizeof(asset::PbrStaticVertex),
                    rhi::BufferUsage::Vertex | rhi::BufferUsage::ShaderDeviceAddress,
                    rhi::ResourceState::VertexAndIndexBuffer, "GlobalPbrVertexArena", nullptr)) {
                return false;
            }
            Impl->VertexArena.GrowCapacity(NewCap);
            (void)Impl->VertexArena.Allocate(NeedVerts, VtxOffset);
        }

        u32 IdxOffset = 0;
        if (!Impl->IndexArena.Allocate(NeedIndices, IdxOffset)) {
            const u32 NewCap =
                std::max(Impl->IndexArena.GetCapacity() * 2u,
                         Impl->IndexArena.GetHighWaterMark() + NeedIndices + 131072u);
            if (!Impl->GrowArenaBuffer(
                    Impl->IndexBuffer, Impl->IndexArena.GetHighWaterMark(), NewCap, sizeof(u32),
                    rhi::BufferUsage::Index | rhi::BufferUsage::ShaderDeviceAddress,
                    rhi::ResourceState::VertexAndIndexBuffer, "GlobalPbrIndexArena", nullptr)) {
                return false;
            }
            Impl->IndexArena.GrowCapacity(NewCap);
            (void)Impl->IndexArena.Allocate(NeedIndices, IdxOffset);
        }

        u32 ExtraOffset = 0;
        if (CpuMesh->HasExtraAttributes()) {
            if (!Impl->ExtraArena.Allocate(NeedVerts, ExtraOffset)) {
                const u32 NewCap =
                    std::max(Impl->ExtraArena.GetCapacity() * 2u,
                             Impl->ExtraArena.GetHighWaterMark() + NeedVerts + 32768u);
                if (!Impl->GrowArenaBuffer(
                        Impl->ExtraVertexBuffer, Impl->ExtraArena.GetHighWaterMark(), NewCap,
                        sizeof(asset::ExtraMeshVertex),
                        rhi::BufferUsage::Storage | rhi::BufferUsage::ShaderDeviceAddress,
                        rhi::ResourceState::ShaderRead, "GlobalExtraVertexArena",
                        &Impl->ExtraVertexBindlessIndex)) {
                    return false;
                }
                Impl->ExtraArena.GrowCapacity(NewCap);
                (void)Impl->ExtraArena.Allocate(NeedVerts, ExtraOffset);
            }
        }

        if (!Impl->Device->UploadBufferData(
                Impl->VertexBuffer, CpuMesh->Vertices.data(), VtxBytes,
                static_cast<usize>(VtxOffset) * sizeof(asset::PbrStaticVertex)) ||
            !Impl->Device->UploadBufferData(Impl->IndexBuffer, CpuMesh->Indices.data(), IdxBytes,
                                            static_cast<usize>(IdxOffset) * sizeof(u32))) {
            return false;
        }

        if (CpuMesh->HasExtraAttributes()) {
            if (!Impl->Device->UploadBufferData(
                    Impl->ExtraVertexBuffer, CpuMesh->ExtraVertices.data(), ExtraBytes,
                    static_cast<usize>(ExtraOffset) * sizeof(asset::ExtraMeshVertex))) {
                return false;
            }
        }

        MeshEntry.VertexOffset = VtxOffset;
        MeshEntry.VertexCount = NeedVerts;
        MeshEntry.ExtraOffset = ExtraOffset;
        MeshEntry.ExtraCount = CpuMesh->HasExtraAttributes() ? NeedVerts : 0u;
        MeshEntry.IndexOffset = IdxOffset;
        MeshEntry.IndexCount = NeedIndices;
        MeshEntry.MaterialSlotPaths = CpuMesh->MaterialSlotPaths;
        MeshEntry.Submeshes.clear();
        MeshEntry.Submeshes.reserve(CpuMesh->Submeshes.size());

        for (const asset::SubmeshBinaryDesc& Sub : CpuMesh->Submeshes) {
            GpuSubmeshDrawSlice Slice{};
            Slice.FirstIndex = IdxOffset + Sub.Lods[0].FirstIndex;
            Slice.IndexCount = Sub.Lods[0].IndexCount;
            Slice.BaseVertex = static_cast<i32>(VtxOffset + Sub.BaseVertex);
            Slice.ExtraVertexBase = ExtraOffset + Sub.BaseVertex;
            Slice.MaterialIndex = Sub.MaterialSlot;
            Slice.VertexFlags = CpuMesh->Header.VertexFlags;
            Slice.LocalSphereCenter =
                core::Vec3{Sub.BoundingSphere[0], Sub.BoundingSphere[1], Sub.BoundingSphere[2]};
            Slice.LocalSphereRadius = std::max(0.01f, Sub.BoundingSphere[3]);
            MeshEntry.Submeshes.push_back(Slice);
        }

        MeshEntry.Uploaded = true;
        Impl->FrameUploadedBytes += TotalMeshBytes;
        Impl->TotalUploadedBytes += TotalMeshBytes;
    }

    OutSlices = MeshEntry.Submeshes;
    for (GpuSubmeshDrawSlice& Slice : OutSlices) {
        std::string_view TargetMatPath = MaterialOverridePath;
        if (TargetMatPath.empty() && Slice.MaterialIndex < MeshEntry.MaterialSlotPaths.size()) {
            TargetMatPath = MeshEntry.MaterialSlotPaths[Slice.MaterialIndex];
        }
        Slice.MaterialIndex = Impl->ResolveMaterialIndex(Assets, TargetMatPath, WaitIfLoading);
        if (Slice.MaterialIndex < Impl->MaterialCpuTable.size()) {
            Slice.DoubleSided =
                (Impl->MaterialCpuTable[Slice.MaterialIndex].MaterialFlags & 2u) != 0u;
        }
    }

    return true;
}

void GpuAssetCache::SyncMaterialBuffer() {
    if (!IsInitialized() || !Impl->MaterialsDirty || Impl->MaterialCpuTable.empty()) {
        return;
    }
    (void)Impl->Device->UploadBufferData(Impl->MaterialBuffer, Impl->MaterialCpuTable.data(),
                                         Impl->MaterialCpuTable.size() * sizeof(GpuMaterialData),
                                         0);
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
                } else {
                    Impl->PendingArenaFrees.push_back(DeferredArenaFreeEntry{
                        .RetireTimelineValue = RetireVal,
                        .VertexOffset = It->second.VertexOffset,
                        .VertexCount = It->second.VertexCount,
                        .IndexOffset = It->second.IndexOffset,
                        .IndexCount = It->second.IndexCount,
                        .ExtraOffset = It->second.ExtraOffset,
                        .ExtraCount = It->second.ExtraCount,
                    });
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

rhi::BufferHandle GpuAssetCache::GetMaterialBuffer() const noexcept {
    return Impl ? Impl->MaterialBuffer : rhi::BufferHandle{};
}

u32 GpuAssetCache::GetExtraVertexBindlessIndex() const noexcept {
    return Impl ? Impl->ExtraVertexBindlessIndex : rhi::Device::InvalidBindlessIndex;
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
        return nlohmann::json{{"subsystem", "plana::render::GpuAssetCache"},
                              {"initialized", false}};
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
        {"last_frame_uploaded_bytes", Impl->LastFrameUploadedBytes},
        {"total_uploaded_bytes", Impl->TotalUploadedBytes},
    };
}

}  // namespace plana::render
