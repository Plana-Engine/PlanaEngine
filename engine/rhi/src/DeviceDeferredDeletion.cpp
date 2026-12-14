// Device deferred deletion: GPU objects are destroyed once the frames that used them have finished.

#include "DeviceInternal.h"

namespace plana::rhi {

void DestroyDeferredEntryNow(DeviceImplState& State, DeferredDeletionEntry& Entry) {
    if (State.LogicalDevice == VK_NULL_HANDLE) {
        return;
    }
    switch (Entry.Kind) {
        case DeferredResourceKind::Buffer:
            if (Entry.Buffer != VK_NULL_HANDLE && State.Allocator != VK_NULL_HANDLE) {
                vmaDestroyBuffer(State.Allocator, Entry.Buffer, Entry.Allocation);
            }
            break;
        case DeferredResourceKind::Texture:
            for (VkImageView SubView : Entry.ExtraViews) {
                if (SubView != VK_NULL_HANDLE) {
                    vkDestroyImageView(State.LogicalDevice, SubView, nullptr);
                }
            }
            if (Entry.MainView != VK_NULL_HANDLE) {
                vkDestroyImageView(State.LogicalDevice, Entry.MainView, nullptr);
            }
            if (Entry.Image != VK_NULL_HANDLE && State.Allocator != VK_NULL_HANDLE) {
                vmaDestroyImage(State.Allocator, Entry.Image, Entry.Allocation);
            }
            break;
        case DeferredResourceKind::Sampler:
            if (Entry.Sampler != VK_NULL_HANDLE) {
                vkDestroySampler(State.LogicalDevice, Entry.Sampler, nullptr);
            }
            break;
        case DeferredResourceKind::Shader:
            if (Entry.ShaderModule != VK_NULL_HANDLE) {
                vkDestroyShaderModule(State.LogicalDevice, Entry.ShaderModule, nullptr);
            }
            break;
        case DeferredResourceKind::Pipeline:
            if (Entry.Pipeline != VK_NULL_HANDLE) {
                vkDestroyPipeline(State.LogicalDevice, Entry.Pipeline, nullptr);
            }
            if (Entry.PipelineLayout != VK_NULL_HANDLE) {
                vkDestroyPipelineLayout(State.LogicalDevice, Entry.PipelineLayout, nullptr);
            }
            break;
        case DeferredResourceKind::AccelerationStructure:
            if (Entry.AccelerationStructure != VK_NULL_HANDLE) {
                vkDestroyAccelerationStructureKHR(State.LogicalDevice, Entry.AccelerationStructure, nullptr);
            }
            break;
    }
}

u32 FlushDeferredGarbage(DeviceImplState& State, u64 CompletedTimelineValue, bool ForceAll) {
    u32 Reclaimed = 0;

    std::erase_if(State.PendingBindlessFrees, [&](const DeferredBindlessFreeEntry& Item) {
        if (!ForceAll && Item.RetireTimelineValue > CompletedTimelineValue) {
            return false;
        }
        switch (Item.Domain) {
            case BindlessDomain::Texture2D:
                State.FreeBindlessTextureSlots.push_back(Item.SlotIndex);
                break;
            case BindlessDomain::StorageBuffer:
                State.FreeBindlessBufferSlots.push_back(Item.SlotIndex);
                break;
            case BindlessDomain::Cubemap:
                State.FreeBindlessCubemapSlots.push_back(Item.SlotIndex);
                break;
            case BindlessDomain::ShadowArray:
                State.FreeBindlessShadowArraySlots.push_back(Item.SlotIndex);
                break;
        }
        ++Reclaimed;
        return true;
    });

    std::erase_if(State.PendingDeletions, [&](DeferredDeletionEntry& Entry) {
        if (!ForceAll && Entry.RetireTimelineValue > CompletedTimelineValue) {
            return false;
        }
        DestroyDeferredEntryNow(State, Entry);
        ++Reclaimed;
        return true;
    });

    State.TotalGarbageCollected += Reclaimed;
    return Reclaimed;
}

u32 Device::CollectGarbage() {
    if (!IsInitialized() || Impl->FrameActive) {
        return 0;
    }
    return FlushDeferredGarbage(*Impl, GetCompletedTimelineValue(), false);
}

u32 Device::GetPendingDeletionCount() const noexcept {
    if (!Impl) {
        return 0;
    }
    return static_cast<u32>(Impl->PendingDeletions.size() + Impl->PendingBindlessFrees.size());
}

}  // namespace plana::rhi
