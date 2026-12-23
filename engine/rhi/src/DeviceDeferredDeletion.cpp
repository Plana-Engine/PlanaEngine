#include "DeviceInternal.h"

namespace plana::rhi {

namespace {

void Destroy(DeviceImplState& State, const BufferObject& Buffer) {
    vmaDestroyBuffer(State.Allocator, Buffer.Buffer, Buffer.Allocation);
}

void Destroy(DeviceImplState& State, const TextureObject& Texture) {
    for (const SubresourceImageView& SubView : Texture.SubViews) {
        vkDestroyImageView(State.LogicalDevice, SubView.View, nullptr);
    }
    vkDestroyImageView(State.LogicalDevice, Texture.DepthOnlySampleView, nullptr);
    vkDestroyImageView(State.LogicalDevice, Texture.View, nullptr);
    vmaDestroyImage(State.Allocator, Texture.Image, Texture.Allocation);
}

void Destroy(DeviceImplState& State, const SamplerObject& Sampler) {
    vkDestroySampler(State.LogicalDevice, Sampler.Sampler, nullptr);
}

void Destroy(DeviceImplState& State, const ShaderObject& Shader) {
    vkDestroyShaderModule(State.LogicalDevice, Shader.Module, nullptr);
}

void Destroy(DeviceImplState& State, const PipelineObject& Pipeline) {
    vkDestroyPipeline(State.LogicalDevice, Pipeline.Pipeline, nullptr);
    vkDestroyPipelineLayout(State.LogicalDevice, Pipeline.Layout, nullptr);
}

void Destroy(DeviceImplState& State, const AccelerationStructureObject& Structure) {
    vkDestroyAccelerationStructureKHR(State.LogicalDevice, Structure.Structure, nullptr);
}

void Destroy([[maybe_unused]] DeviceImplState& State, const BindlessSlot& Slot) {
    Slot.Table->FreeIndices.push_back(Slot.Index);
}

}  // namespace

void DestroyObject(DeviceImplState& State, const RetiredObject& Object) {
    std::visit(
        [&State](const auto& Each) {
            Destroy(State, Each);
        },
        Object
    );
}

void Retire(DeviceImplState& State, RetiredObject Object) {
    const u64 RetireValue = State.GetSafeRetireTimelineValue();
    if (State.GetCompletedTimelineValue() >= RetireValue) {
        DestroyObject(State, Object);
        ++State.TotalGarbageCollected;
    } else {
        State.PendingReleases.push_back(
            PendingRelease{.RetireTimelineValue = RetireValue, .Object = std::move(Object)}
        );
    }
}

u32 DestroyRetiredUpTo(DeviceImplState& State, u64 CompletedTimelineValue) {
    const usize Destroyed = std::erase_if(State.PendingReleases, [&](const PendingRelease& Pending) {
        if (Pending.RetireTimelineValue > CompletedTimelineValue) {
            return false;
        }
        DestroyObject(State, Pending.Object);
        return true;
    });
    State.TotalGarbageCollected += Destroyed;
    return static_cast<u32>(Destroyed);
}

u32 Device::CollectGarbage() {
    if (!IsInitialized() || Impl->FrameActive) {
        return 0;
    }
    return DestroyRetiredUpTo(*Impl, Impl->GetCompletedTimelineValue());
}

u32 Device::GetPendingDeletionCount() const noexcept {
    return static_cast<u32>(Impl->PendingReleases.size());
}

}  // namespace plana::rhi
