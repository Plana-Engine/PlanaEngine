#include <algorithm>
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

void GpuAssetCache::ImplState::RetireTextureResources(const CachedGpuTexture& Texture) {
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

void GpuAssetCache::ImplState::LogTextureFallback(
    CachedGpuTexture& Entry,
    std::string_view Path,
    std::string_view Reason
) {
    if (!Entry.FailureLogged) {
        Entry.FailureLogged = true;
        PLANA_LOG_WARN("Texture '{}' uses the fallback texture: {}", Path, Reason);
    }
}

u32 GpuAssetCache::ImplState::ResolveTextureBindless(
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
    const asset::AssetLoadState State =
        Entry.CpuLease.IsValid() ? Assets.GetTextureState(Entry.CpuLease.Get()) : asset::AssetLoadState::Unloaded;
    if (State == asset::AssetLoadState::Unloaded) {
        Entry.CpuLease = WaitIfLoading ? Assets.LoadTextureSync(Key) : Assets.LoadTextureAsync(Key);
    } else if (WaitIfLoading && State == asset::AssetLoadState::Loading) {
        Assets.Wait(Entry.CpuLease.Get());
    }

    const u32 Current = Entry.UploadedFrom.IsValid() ? Entry.BindlessIndex : FallbackBindless;
    if (Entry.UploadedFrom.IsValid() && Entry.UploadedFrom == Entry.CpuLease.Get()) {
        return Current;
    }

    const asset::TextureAssetPtr CpuTexture = Assets.GetTexture(Entry.CpuLease.Get());
    if (!CpuTexture || CpuTexture->Mips.empty()) {
        return Current;
    }

    usize TotalBytes = 0;
    for (const asset::TextureMipPayload& Mip : CpuTexture->Mips) {
        TotalBytes += Mip.Pixels.size();
    }
    if (!CanAffordUpload(TotalBytes, WaitIfLoading)) {
        return Current;
    }
    const rhi::Format GpuFormat = ToRhiTextureFormat(CpuTexture->Header.PixelFormat);
    if (GpuFormat == rhi::Format::Undefined) {
        LogTextureFallback(Entry, Key, "its pixel format cannot be uploaded");
        return Current;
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
        return Current;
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
        return Current;
    }

    const bool IsCube = (CpuTexture->Header.IsCubemap != 0);
    const u32 BoundSlot = IsCube ? Device->RegisterBindlessCubemap(GpuTexture, MaterialSampler)
                                 : Device->RegisterBindlessTexture(GpuTexture, MaterialSampler);
    if (BoundSlot == rhi::Device::InvalidBindlessIndex) {
        Device->DestroyTexture(GpuTexture);
        LogTextureFallback(Entry, Key, "no free bindless texture slot");
        return Current;
    }

    RetireTextureResources(Entry);
    Entry.GpuTexture = GpuTexture;
    Entry.IsCubemap = IsCube;
    Entry.BindlessIndex = BoundSlot;
    Entry.UploadedFrom = Entry.CpuLease.Get();
    FrameUploadedBytes += TotalBytes;
    TotalUploadedBytes += TotalBytes;
    return Entry.BindlessIndex;
}

u32 GpuAssetCache::ResolveTexture(asset::AssetManager& Assets, std::string_view LogicalPath, bool WaitIfLoading) {
    if (!Impl) {
        return rhi::Device::InvalidBindlessIndex;
    }
    return Impl->ResolveTextureBindless(Assets, LogicalPath, rhi::Device::InvalidBindlessIndex, WaitIfLoading);
}

}  // namespace plana::render
