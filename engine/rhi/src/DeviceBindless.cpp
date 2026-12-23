#include <algorithm>

#include "DeviceInternal.h"

namespace plana::rhi {

namespace {

[[nodiscard]] u32 TakeIndex(BindlessTable& Table) {
    if (!Table.FreeIndices.empty()) {
        const u32 Index = Table.FreeIndices.back();
        Table.FreeIndices.pop_back();
        Table.Registered[Index] = true;
        return Index;
    }
    if (Table.Registered.size() < Table.Capacity) {
        Table.Registered.push_back(true);
        return static_cast<u32>(Table.Registered.size() - 1u);
    }
    return Device::InvalidBindlessIndex;
}

[[nodiscard]] VkWriteDescriptorSet MakeDescriptorWrite(
    const DeviceImplState& State,
    const BindlessTable& Table,
    u32 Index
) {
    VkWriteDescriptorSet Write{};
    Write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    Write.dstSet = State.BindlessSet;
    Write.dstBinding = Table.Binding;
    Write.dstArrayElement = Index;
    Write.descriptorCount = 1;
    Write.descriptorType = Table.Type;
    return Write;
}

[[nodiscard]] VkImageLayout GetSampledLayout(Format PixelFormat) noexcept {
    if (HasStencilAspect(PixelFormat)) {
        return VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    }
    return IsDepthFormat(PixelFormat) ? VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL
                                      : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
}

void WriteTexture(
    const DeviceImplState& State,
    const BindlessTable& Table,
    u32 Index,
    const TextureObject& Texture,
    const SamplerObject& Sampler
) {
    const VkDescriptorImageInfo ImageInfo{
        .sampler = Sampler.Sampler,
        .imageView = Texture.DepthOnlySampleView != VK_NULL_HANDLE ? Texture.DepthOnlySampleView : Texture.View,
        .imageLayout = GetSampledLayout(Texture.Description.PixelFormat),
    };
    VkWriteDescriptorSet Write = MakeDescriptorWrite(State, Table, Index);
    Write.pImageInfo = &ImageInfo;
    vkUpdateDescriptorSets(State.LogicalDevice, 1, &Write, 0, nullptr);
}

[[nodiscard]] u32 RegisterTexture(
    DeviceImplState& State,
    BindlessTable& Table,
    const TextureObject& Texture,
    const SamplerObject& Sampler
) {
    const u32 Index = TakeIndex(Table);
    if (Index != Device::InvalidBindlessIndex) {
        WriteTexture(State, Table, Index, Texture, Sampler);
    }
    return Index;
}

void Unregister(DeviceImplState& State, BindlessTable& Table, u32 Index) {
    if (Table.IsRegistered(Index)) {
        Table.Registered[Index] = false;
        Retire(State, BindlessSlot{.Table = &Table, .Index = Index});
    }
}

}  // namespace

u32 Device::RegisterBindlessTexture(TextureHandle Texture, SamplerHandle Sampler) {
    const TextureObject* FoundTexture = Impl->Textures.Find(Texture);
    const SamplerObject* FoundSampler = Impl->Samplers.Find(Sampler);
    if (FoundTexture == nullptr || FoundSampler == nullptr) {
        return InvalidBindlessIndex;
    }
    return RegisterTexture(*Impl, Impl->BindlessTextures, *FoundTexture, *FoundSampler);
}

void Device::UpdateBindlessTexture(u32 BindlessIndex, TextureHandle Texture, SamplerHandle Sampler) {
    const TextureObject* FoundTexture = Impl->Textures.Find(Texture);
    const SamplerObject* FoundSampler = Impl->Samplers.Find(Sampler);
    if (FoundTexture != nullptr && FoundSampler != nullptr && Impl->BindlessTextures.IsRegistered(BindlessIndex)) {
        WriteTexture(*Impl, Impl->BindlessTextures, BindlessIndex, *FoundTexture, *FoundSampler);
    }
}

void Device::UnregisterBindlessTexture(u32 BindlessIndex) {
    Unregister(*Impl, Impl->BindlessTextures, BindlessIndex);
}

u32 Device::RegisterBindlessCubemap(TextureHandle CubemapTexture, SamplerHandle Sampler) {
    const TextureObject* FoundTexture = Impl->Textures.Find(CubemapTexture);
    const SamplerObject* FoundSampler = Impl->Samplers.Find(Sampler);
    if (FoundTexture == nullptr || FoundSampler == nullptr ||
        FoundTexture->Description.Dimension != TextureDimension::TextureCube) {
        return InvalidBindlessIndex;
    }
    return RegisterTexture(*Impl, Impl->BindlessCubemaps, *FoundTexture, *FoundSampler);
}

void Device::UnregisterBindlessCubemap(u32 BindlessIndex) {
    Unregister(*Impl, Impl->BindlessCubemaps, BindlessIndex);
}

u32 Device::RegisterBindlessShadowArray(TextureHandle DepthArrayTexture, SamplerHandle ComparisonSampler) {
    const TextureObject* FoundTexture = Impl->Textures.Find(DepthArrayTexture);
    const SamplerObject* FoundSampler = Impl->Samplers.Find(ComparisonSampler);
    if (FoundTexture == nullptr || FoundSampler == nullptr || !IsDepthFormat(FoundTexture->Description.PixelFormat) ||
        !FoundSampler->Description.CompareEnable) {
        return InvalidBindlessIndex;
    }
    return RegisterTexture(*Impl, Impl->BindlessShadowArrays, *FoundTexture, *FoundSampler);
}

void Device::UnregisterBindlessShadowArray(u32 BindlessIndex) {
    Unregister(*Impl, Impl->BindlessShadowArrays, BindlessIndex);
}

u32 Device::RegisterBindlessStorageBuffer(BufferHandle Buffer) {
    const BufferObject* FoundBuffer = Impl->Buffers.Find(Buffer);
    if (FoundBuffer == nullptr) {
        return InvalidBindlessIndex;
    }
    const u32 Index = TakeIndex(Impl->BindlessBuffers);
    if (Index == InvalidBindlessIndex) {
        return InvalidBindlessIndex;
    }
    const VkDescriptorBufferInfo BufferInfo{
        .buffer = FoundBuffer->Buffer,
        .offset = 0,
        .range = std::min(FoundBuffer->Description.SizeBytes, Impl->Properties.MaxStorageBufferRange),
    };
    VkWriteDescriptorSet Write = MakeDescriptorWrite(*Impl, Impl->BindlessBuffers, Index);
    Write.pBufferInfo = &BufferInfo;
    vkUpdateDescriptorSets(Impl->LogicalDevice, 1, &Write, 0, nullptr);
    return Index;
}

void Device::UnregisterBindlessStorageBuffer(u32 BindlessIndex) {
    Unregister(*Impl, Impl->BindlessBuffers, BindlessIndex);
}

u32 Device::GetRecycledBindlessTextureSlotCount() const noexcept {
    return static_cast<u32>(Impl->BindlessTextures.FreeIndices.size());
}

}  // namespace plana::rhi
