#include "SampledTexture.h"

#include <utility>

namespace plana::render {

core::Result<SampledTexture> CreateSampledTexture(
    rhi::Device& Device,
    rhi::SamplerHandle Sampler,
    const rhi::TextureDescription& Description,
    std::span<const rhi::TextureUploadSlice> Slices
) {
    SampledTexture Created{
        .Texture = Device.CreateTexture(Description),
        .IsCubemap = Description.Dimension == rhi::TextureDimension::TextureCube,
    };
    if (!Created.Texture.IsValid()) {
        return core::Fail(core::ErrorCode::DeviceLost, "creating the GPU texture failed");
    }
    if (!Slices.empty() && !Device.UploadTextureSubresources(Created.Texture, Slices, rhi::ResourceState::ShaderRead)) {
        Device.DestroyTexture(Created.Texture);
        return core::Fail(core::ErrorCode::InvalidData, "uploading its mips failed (size does not match the format?)");
    }
    Created.BindlessIndex = Created.IsCubemap ? Device.RegisterBindlessCubemap(Created.Texture, Sampler)
                                              : Device.RegisterBindlessTexture(Created.Texture, Sampler);
    if (Created.BindlessIndex == rhi::Device::InvalidBindlessIndex) {
        Device.DestroyTexture(Created.Texture);
        return core::Fail(core::ErrorCode::Refused, "no free bindless texture slot");
    }
    return Created;
}

core::Result<SampledTexture> CreateSampledTexture2D(
    rhi::Device& Device,
    rhi::SamplerHandle Sampler,
    core::UVec2 Size,
    rhi::Format Format,
    std::span<const std::byte> Pixels,
    std::string DebugName
) {
    const rhi::TextureUploadSlice Slice{.Pixels = Pixels.data(), .SizeBytes = Pixels.size()};
    return CreateSampledTexture(
        Device,
        Sampler,
        rhi::TextureDescription{
            .Width = Size.x,
            .Height = Size.y,
            .PixelFormat = Format,
            .Usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDestination,
            .DebugName = std::move(DebugName),
        },
        std::span(&Slice, 1u)
    );
}

void DestroySampledTexture(rhi::Device& Device, SampledTexture& Texture) {
    if (!Texture.IsValid()) {
        return;
    }
    if (Texture.IsCubemap) {
        Device.UnregisterBindlessCubemap(Texture.BindlessIndex);
    } else {
        Device.UnregisterBindlessTexture(Texture.BindlessIndex);
    }
    Device.DestroyTexture(Texture.Texture);
    Texture = SampledTexture{};
}

}  // namespace plana::render
