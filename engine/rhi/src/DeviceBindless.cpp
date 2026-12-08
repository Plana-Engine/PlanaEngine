// Device bindless tables: slots for textures, storage buffers, cubemaps and shadow arrays.

#include <algorithm>

#include "DeviceInternal.h"

namespace plana::rhi {

u32 Device::RegisterBindlessTexture(TextureHandle Texture, SamplerHandle Sampler) {
    const TextureSlot* FoundTexture = Impl->FindTexture(Texture);
    const SamplerSlot* FoundSampler = Impl->FindSampler(Sampler);
    if (FoundTexture == nullptr || FoundSampler == nullptr) {
        return InvalidBindlessIndex;
    }

    u32 Index = InvalidBindlessIndex;
    if (!Impl->FreeBindlessTextureSlots.empty()) {
        Index = Impl->FreeBindlessTextureSlots.back();
        Impl->FreeBindlessTextureSlots.pop_back();
    } else if (Impl->NextBindlessTextureSlot < Impl->MaxBindlessTextures) {
        Index = Impl->NextBindlessTextureSlot++;
        Impl->BindlessTextureAlive.resize(Impl->NextBindlessTextureSlot, 0u);
    } else {
        return InvalidBindlessIndex;
    }
    Impl->BindlessTextureAlive[Index] = 1u;

    VkDescriptorImageInfo ImageInfo{};
    ImageInfo.sampler = FoundSampler->Sampler;
    ImageInfo.imageView = FoundTexture->GetSampledView();
    ImageInfo.imageLayout = FoundTexture->GetSampledLayout();

    VkWriteDescriptorSet Write{};
    Write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    Write.dstSet = Impl->BindlessSet;
    Write.dstBinding = 0;
    Write.dstArrayElement = Index;
    Write.descriptorCount = 1;
    Write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    Write.pImageInfo = &ImageInfo;

    vkUpdateDescriptorSets(Impl->LogicalDevice, 1, &Write, 0, nullptr);
    return Index;
}

void Device::UpdateBindlessTexture(u32 BindlessIndex, TextureHandle Texture, SamplerHandle Sampler) {
    if (!IsInitialized() || BindlessIndex >= Impl->NextBindlessTextureSlot) {
        return;
    }
    const TextureSlot* FoundTexture = Impl->FindTexture(Texture);
    const SamplerSlot* FoundSampler = Impl->FindSampler(Sampler);
    if (FoundTexture == nullptr || FoundSampler == nullptr) {
        return;
    }

    VkDescriptorImageInfo ImageInfo{};
    ImageInfo.sampler = FoundSampler->Sampler;
    ImageInfo.imageView = FoundTexture->GetSampledView();
    ImageInfo.imageLayout = FoundTexture->GetSampledLayout();

    VkWriteDescriptorSet Write{};
    Write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    Write.dstSet = Impl->BindlessSet;
    Write.dstBinding = 0;
    Write.dstArrayElement = BindlessIndex;
    Write.descriptorCount = 1;
    Write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    Write.pImageInfo = &ImageInfo;

    vkUpdateDescriptorSets(Impl->LogicalDevice, 1, &Write, 0, nullptr);
}

void Device::UnregisterBindlessTexture(u32 BindlessIndex) {
    if (!IsInitialized() || BindlessIndex >= Impl->NextBindlessTextureSlot ||
        BindlessIndex >= Impl->BindlessTextureAlive.size() || Impl->BindlessTextureAlive[BindlessIndex] == 0u) {
        return;
    }
    Impl->BindlessTextureAlive[BindlessIndex] = 0u;
    const u64 RetireValue = Impl->GetSafeRetireTimelineValue();
    if (!Impl->FrameActive && GetCompletedTimelineValue() >= RetireValue) {
        Impl->FreeBindlessTextureSlots.push_back(BindlessIndex);
        ++Impl->TotalGarbageCollected;
    } else {
        Impl->PendingBindlessFrees.push_back(
            DeferredBindlessFreeEntry{
                .RetireTimelineValue = RetireValue,
                .Domain = BindlessDomain::Texture2D,
                .SlotIndex = BindlessIndex,
            }
        );
    }
}

u32 Device::RegisterBindlessStorageBuffer(BufferHandle Buffer) {
    const BufferSlot* FoundBuffer = Impl->FindBuffer(Buffer);
    if (FoundBuffer == nullptr) {
        return InvalidBindlessIndex;
    }

    u32 Index = InvalidBindlessIndex;
    if (!Impl->FreeBindlessBufferSlots.empty()) {
        Index = Impl->FreeBindlessBufferSlots.back();
        Impl->FreeBindlessBufferSlots.pop_back();
    } else if (Impl->NextBindlessBufferSlot < Impl->MaxBindlessBuffers) {
        Index = Impl->NextBindlessBufferSlot++;
        Impl->BindlessBufferAlive.resize(Impl->NextBindlessBufferSlot, 0u);
    } else {
        return InvalidBindlessIndex;
    }
    Impl->BindlessBufferAlive[Index] = 1u;

    VkDescriptorBufferInfo BufferInfo{};
    BufferInfo.buffer = FoundBuffer->Buffer;
    BufferInfo.offset = 0;
    const u64 MaxStorageRange = std::max<u64>(1ULL, Impl->Properties.MaxStorageBufferRange);
    BufferInfo.range = std::min(FoundBuffer->Description.SizeBytes, MaxStorageRange);

    VkWriteDescriptorSet Write{};
    Write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    Write.dstSet = Impl->BindlessSet;
    Write.dstBinding = 1;
    Write.dstArrayElement = Index;
    Write.descriptorCount = 1;
    Write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    Write.pBufferInfo = &BufferInfo;

    vkUpdateDescriptorSets(Impl->LogicalDevice, 1, &Write, 0, nullptr);
    return Index;
}

void Device::UnregisterBindlessStorageBuffer(u32 BindlessIndex) {
    if (!IsInitialized() || BindlessIndex >= Impl->NextBindlessBufferSlot ||
        BindlessIndex >= Impl->BindlessBufferAlive.size() || Impl->BindlessBufferAlive[BindlessIndex] == 0u) {
        return;
    }
    Impl->BindlessBufferAlive[BindlessIndex] = 0u;
    const u64 RetireValue = Impl->GetSafeRetireTimelineValue();
    if (!Impl->FrameActive && GetCompletedTimelineValue() >= RetireValue) {
        Impl->FreeBindlessBufferSlots.push_back(BindlessIndex);
        ++Impl->TotalGarbageCollected;
    } else {
        Impl->PendingBindlessFrees.push_back(
            DeferredBindlessFreeEntry{
                .RetireTimelineValue = RetireValue,
                .Domain = BindlessDomain::StorageBuffer,
                .SlotIndex = BindlessIndex,
            }
        );
    }
}

u32 Device::RegisterBindlessCubemap(TextureHandle CubemapTexture, SamplerHandle Sampler) {
    const TextureSlot* FoundTexture = Impl->FindTexture(CubemapTexture);
    const SamplerSlot* FoundSampler = Impl->FindSampler(Sampler);
    if (FoundTexture == nullptr || FoundSampler == nullptr ||
        FoundTexture->Description.Dimension != TextureDimension::TextureCube) {
        return InvalidBindlessIndex;
    }

    u32 Index = InvalidBindlessIndex;
    if (!Impl->FreeBindlessCubemapSlots.empty()) {
        Index = Impl->FreeBindlessCubemapSlots.back();
        Impl->FreeBindlessCubemapSlots.pop_back();
    } else if (Impl->NextBindlessCubemapSlot < Impl->MaxBindlessCubemaps) {
        Index = Impl->NextBindlessCubemapSlot++;
        Impl->BindlessCubemapAlive.resize(Impl->NextBindlessCubemapSlot, 0u);
    } else {
        return InvalidBindlessIndex;
    }
    Impl->BindlessCubemapAlive[Index] = 1u;

    VkDescriptorImageInfo ImageInfo{};
    ImageInfo.sampler = FoundSampler->Sampler;
    ImageInfo.imageView = FoundTexture->View;
    ImageInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    VkWriteDescriptorSet Write{};
    Write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    Write.dstSet = Impl->BindlessSet;
    Write.dstBinding = 2;
    Write.dstArrayElement = Index;
    Write.descriptorCount = 1;
    Write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    Write.pImageInfo = &ImageInfo;

    vkUpdateDescriptorSets(Impl->LogicalDevice, 1, &Write, 0, nullptr);
    return Index;
}

void Device::UnregisterBindlessCubemap(u32 BindlessIndex) {
    if (!IsInitialized() || BindlessIndex >= Impl->NextBindlessCubemapSlot ||
        BindlessIndex >= Impl->BindlessCubemapAlive.size() || Impl->BindlessCubemapAlive[BindlessIndex] == 0u) {
        return;
    }
    Impl->BindlessCubemapAlive[BindlessIndex] = 0u;
    const u64 RetireValue = Impl->GetSafeRetireTimelineValue();
    if (!Impl->FrameActive && GetCompletedTimelineValue() >= RetireValue) {
        Impl->FreeBindlessCubemapSlots.push_back(BindlessIndex);
        ++Impl->TotalGarbageCollected;
    } else {
        Impl->PendingBindlessFrees.push_back(
            DeferredBindlessFreeEntry{
                .RetireTimelineValue = RetireValue,
                .Domain = BindlessDomain::Cubemap,
                .SlotIndex = BindlessIndex,
            }
        );
    }
}

u32 Device::RegisterBindlessShadowArray(TextureHandle DepthArrayTexture, SamplerHandle ComparisonSampler) {
    const TextureSlot* FoundTexture = Impl->FindTexture(DepthArrayTexture);
    const SamplerSlot* FoundSampler = Impl->FindSampler(ComparisonSampler);
    if (FoundTexture == nullptr || FoundSampler == nullptr || !IsDepthFormat(FoundTexture->Description.PixelFormat) ||
        !FoundSampler->Description.CompareEnable) {
        return InvalidBindlessIndex;
    }

    u32 Index = InvalidBindlessIndex;
    if (!Impl->FreeBindlessShadowArraySlots.empty()) {
        Index = Impl->FreeBindlessShadowArraySlots.back();
        Impl->FreeBindlessShadowArraySlots.pop_back();
    } else if (Impl->NextBindlessShadowArraySlot < Impl->MaxBindlessShadowArrays) {
        Index = Impl->NextBindlessShadowArraySlot++;
        Impl->BindlessShadowArrayAlive.resize(Impl->NextBindlessShadowArraySlot, 0u);
    } else {
        return InvalidBindlessIndex;
    }
    Impl->BindlessShadowArrayAlive[Index] = 1u;

    VkDescriptorImageInfo ImageInfo{};
    ImageInfo.sampler = FoundSampler->Sampler;
    ImageInfo.imageView = FoundTexture->View;
    ImageInfo.imageLayout = VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL;

    VkWriteDescriptorSet Write{};
    Write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    Write.dstSet = Impl->BindlessSet;
    Write.dstBinding = 3;
    Write.dstArrayElement = Index;
    Write.descriptorCount = 1;
    Write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    Write.pImageInfo = &ImageInfo;

    vkUpdateDescriptorSets(Impl->LogicalDevice, 1, &Write, 0, nullptr);
    return Index;
}

void Device::UnregisterBindlessShadowArray(u32 BindlessIndex) {
    if (!IsInitialized() || BindlessIndex >= Impl->NextBindlessShadowArraySlot ||
        BindlessIndex >= Impl->BindlessShadowArrayAlive.size() || Impl->BindlessShadowArrayAlive[BindlessIndex] == 0u) {
        return;
    }
    Impl->BindlessShadowArrayAlive[BindlessIndex] = 0u;
    const u64 RetireValue = Impl->GetSafeRetireTimelineValue();
    if (!Impl->FrameActive && GetCompletedTimelineValue() >= RetireValue) {
        Impl->FreeBindlessShadowArraySlots.push_back(BindlessIndex);
        ++Impl->TotalGarbageCollected;
    } else {
        Impl->PendingBindlessFrees.push_back(
            DeferredBindlessFreeEntry{
                .RetireTimelineValue = RetireValue,
                .Domain = BindlessDomain::ShadowArray,
                .SlotIndex = BindlessIndex,
            }
        );
    }
}

u32 Device::GetFreeBindlessTextureSlotCount() const noexcept {
    return Impl ? static_cast<u32>(Impl->FreeBindlessTextureSlots.size()) : 0u;
}

}  // namespace plana::rhi
