#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "GpuAssetCacheState.h"
#include "plana/core/Log.h"

namespace plana::render {

namespace {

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
        case asset::CookedPixelFormat::BC5Unorm:
            return rhi::Format::BC5Unorm;
        case asset::CookedPixelFormat::BC7Unorm:
            return rhi::Format::BC7Unorm;
        case asset::CookedPixelFormat::BC7Srgb:
            return rhi::Format::BC7Srgb;
        case asset::CookedPixelFormat::Undefined:
            break;
    }
    return rhi::Format::Undefined;
}

}  // namespace

u32 GpuAssetCache::ImplState::ResolveTextureBindless(
    asset::AssetManager& Assets,
    std::string_view LogicalPath,
    u32 FallbackBindless,
    bool WaitForAssets
) {
    if (LogicalPath.empty()) {
        return FallbackBindless;
    }

    auto Found = TexturesByPath.find(LogicalPath);
    if (Found == TexturesByPath.end()) {
        Found = TexturesByPath.try_emplace(std::string(LogicalPath)).first;
    }
    CachedGpuTexture& Entry = Found->second;
    Entry.LastUseMark = UseMark;
    EnsureLoading(Assets, Entry.CpuLease, WaitForAssets, [&] {
        return WaitForAssets ? Assets.LoadTextureSync(LogicalPath) : Assets.LoadTextureAsync(LogicalPath);
    });

    // Until the new asset is up, a swapped texture keeps its old GPU copy.
    const u32 Current = Entry.UploadedFrom.IsValid() ? Entry.Gpu.BindlessIndex : FallbackBindless;
    if (Entry.UploadedFrom.IsValid() && Entry.UploadedFrom == Entry.CpuLease.Get()) {
        return Current;
    }
    const asset::TextureAssetPtr CpuTexture = Assets.TryGetTexture(Entry.CpuLease.Get());
    if (!CpuTexture || CpuTexture->Mips.empty()) {
        return Current;
    }

    usize TotalBytes = 0;
    std::vector<rhi::TextureUploadSlice> Slices;
    Slices.reserve(CpuTexture->Mips.size());
    for (const asset::TextureMipPayload& Mip : CpuTexture->Mips) {
        TotalBytes += Mip.Pixels.size();
        Slices.push_back(
            rhi::TextureUploadSlice{
                .MipLevel = Mip.MipLevel,
                .ArrayLayer = Mip.ArrayLayer,
                .Pixels = Mip.Pixels.data(),
                .SizeBytes = Mip.Pixels.size(),
            }
        );
    }
    if (!CanAffordUpload(TotalBytes, WaitForAssets)) {
        return Current;
    }

    const core::Result<SampledTexture> Created = CreateSampledTexture(
        *Device,
        MaterialSampler,
        rhi::TextureDescription{
            .Width = CpuTexture->Header.Width,
            .Height = CpuTexture->Header.Height,
            .MipLevels = CpuTexture->Header.MipLevels,
            .ArrayLayers = CpuTexture->Header.ArrayLayers,
            .Dimension = CpuTexture->Header.IsCubemap != 0 ? rhi::TextureDimension::TextureCube
                                                           : rhi::TextureDimension::Texture2D,
            .PixelFormat = ToRhiTextureFormat(CpuTexture->Header.PixelFormat),
            .Usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDestination,
            .DebugName = Found->first,
        },
        Slices
    );
    if (!Created) {
        if (!Entry.FailureLogged) {
            PLANA_LOG_WARN("Texture '{}' uses the fallback texture: {}", LogicalPath, Created.error().Message);
        }
        Entry.FailureLogged = true;
        return Current;
    }
    DestroySampledTexture(*Device, Entry.Gpu);
    Entry.Gpu = *Created;
    Entry.UploadedFrom = Entry.CpuLease.Get();
    CountUpload(TotalBytes);
    return Entry.Gpu.BindlessIndex;
}

u32 GpuAssetCache::ResolveTexture(asset::AssetManager& Assets, std::string_view LogicalPath, bool WaitForAssets) {
    return Impl->ResolveTextureBindless(Assets, LogicalPath, rhi::Device::InvalidBindlessIndex, WaitForAssets);
}

}  // namespace plana::render
