#pragma once

#include <span>
#include <string>

#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/rhi/Device.h"

namespace plana::render {

// A texture and the bindless slot that shaders sample it through.
struct SampledTexture {
    rhi::TextureHandle Texture{};
    u32 BindlessIndex = rhi::Device::InvalidBindlessIndex;
    bool IsCubemap = false;

    [[nodiscard]] bool IsValid() const noexcept {
        return Texture.IsValid();
    }
};

// Without slices the texture holds no pixels until the caller renders to it.
[[nodiscard]] core::Result<SampledTexture> CreateSampledTexture(
    rhi::Device& Device,
    rhi::SamplerHandle Sampler,
    const rhi::TextureDescription& Description,
    std::span<const rhi::TextureUploadSlice> Slices
);

[[nodiscard]] core::Result<SampledTexture> CreateSampledTexture2D(
    rhi::Device& Device,
    rhi::SamplerHandle Sampler,
    core::UVec2 Size,
    rhi::Format Format,
    std::span<const std::byte> Pixels,
    std::string DebugName
);

void DestroySampledTexture(rhi::Device& Device, SampledTexture& Texture);

}  // namespace plana::render
