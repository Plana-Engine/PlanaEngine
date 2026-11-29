#pragma once

#include <volk.h>

#if defined(_MSC_VER)
#pragma warning(push, 0)
#elif defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wall"
#pragma clang diagnostic ignored "-Wextra"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#endif

#define VMA_STATIC_VULKAN_FUNCTIONS 0
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1
#if __has_include(<vma/vk_mem_alloc.h>)
#include <vma/vk_mem_alloc.h>
#else
#include <vk_mem_alloc.h>
#endif

#if defined(_MSC_VER)
#pragma warning(pop)
#elif defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#include <array>
#include <mutex>
#include <string>
#include <vector>

#include "plana/rhi/Device.h"

namespace plana::rhi {

struct SyncAccessInfo {
    VkPipelineStageFlags2 StageMask = VK_PIPELINE_STAGE_2_NONE;
    VkAccessFlags2 AccessMask = VK_ACCESS_2_NONE;
    VkImageLayout ImageLayout = VK_IMAGE_LAYOUT_UNDEFINED;
};

[[nodiscard]] VkFormat ToVkFormat(Format Fmt) noexcept;
[[nodiscard]] Format FromVkFormat(VkFormat Fmt) noexcept;
[[nodiscard]] SyncAccessInfo MapResourceState(ResourceState State, bool IsDepth,
                                              bool IsSourceBarrier) noexcept;

struct BufferSlot {
    VkBuffer Buffer = VK_NULL_HANDLE;
    VmaAllocation Allocation = VK_NULL_HANDLE;
    VmaAllocationInfo AllocInfo{};
    BufferDesc Desc{};
    VkDeviceAddress DeviceAddress = 0;
    u32 Generation = 1;
    bool Alive = false;
};

struct TextureSlot {
    VkImage Image = VK_NULL_HANDLE;
    VkImageView View = VK_NULL_HANDLE;
    VmaAllocation Allocation = VK_NULL_HANDLE;
    TextureDesc Desc{};
    VkFormat NativeFormat = VK_FORMAT_UNDEFINED;
    VkImageAspectFlags AspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    u32 Generation = 1;
    bool Alive = false;
};

struct SamplerSlot {
    VkSampler Sampler = VK_NULL_HANDLE;
    SamplerDesc Desc{};
    u32 Generation = 1;
    bool Alive = false;
};

struct ShaderSlot {
    VkShaderModule Module = VK_NULL_HANDLE;
    ShaderStage Stage = ShaderStage::Vertex;
    std::string EntryPoint = "main";
    std::string DebugName;
    u32 Generation = 1;
    bool Alive = false;
};

struct PipelineSlot {
    VkPipeline Pipeline = VK_NULL_HANDLE;
    VkPipelineLayout Layout = VK_NULL_HANDLE;
    u32 PushConstantBytes = 0;
    std::string DebugName;
    u32 Generation = 1;
    bool Alive = false;
};

struct TimestampScopeRecord {
    std::string Name;
    u32 StartQuery = 0;
    u32 EndQuery = 0;
};

struct FrameSyncSlot {
    static constexpr u32 MaxTimestampQueries = 64;

    VkCommandPool CommandPool = VK_NULL_HANDLE;
    VkCommandBuffer CommandBuffer = VK_NULL_HANDLE;
    VkFence InFlightFence = VK_NULL_HANDLE;
    VkSemaphore ImageAvailableSemaphore = VK_NULL_HANDLE;
    VkQueryPool TimestampPool = VK_NULL_HANDLE;
    u32 NextTimestampQuery = 0;
    u32 OpenScopeQuery = 0xFFFFFFFFu;
    std::string OpenScopeName;
    std::vector<TimestampScopeRecord> TimestampScopes;
    bool TimestampsSubmitted = false;
    bool TimestampsHarvested = true;
    u64 TimelineTargetValue = 0;
};

struct DeviceImplState {
    static constexpr u32 MaxFramesInFlight = 2;

    DeviceConfig Config{};
    DeviceProperties Properties{};
    bool Initialized = false;
    bool ValidationEnabled = false;

    VkInstance Instance = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT DebugMessenger = VK_NULL_HANDLE;
    VkSurfaceKHR Surface = VK_NULL_HANDLE;
    VkPhysicalDevice PhysicalDevice = VK_NULL_HANDLE;
    VkDevice LogicalDevice = VK_NULL_HANDLE;

    u32 GraphicsQueueFamily = 0;
    VkQueue GraphicsQueue = VK_NULL_HANDLE;
    VmaAllocator Allocator = VK_NULL_HANDLE;

    VkCommandPool ImmediatePool = VK_NULL_HANDLE;
    VkCommandBuffer ImmediateCmd = VK_NULL_HANDLE;
    VkFence ImmediateFence = VK_NULL_HANDLE;

    VkSemaphore TimelineSemaphore = VK_NULL_HANDLE;
    u64 NextTimelineValue = 0;

    VkDescriptorPool BindlessPool = VK_NULL_HANDLE;
    VkDescriptorSetLayout BindlessLayout = VK_NULL_HANDLE;
    VkDescriptorSet BindlessSet = VK_NULL_HANDLE;
    u32 MaxBindlessTextures = 0;
    u32 MaxBindlessBuffers = 0;
    u32 NextBindlessTextureSlot = 0;
    u32 NextBindlessBufferSlot = 0;

    VkSwapchainKHR Swapchain = VK_NULL_HANDLE;
    VkFormat SwapchainVkFormat = VK_FORMAT_UNDEFINED;
    Format SwapchainRhiFormat = Format::Undefined;
    u32 SwapchainWidth = 0;
    u32 SwapchainHeight = 0;
    std::vector<VkImage> SwapchainImages;
    std::vector<VkImageView> SwapchainViews;
    std::vector<VkSemaphore> SwapchainRenderFinishedSemaphores;
    std::vector<bool> SwapchainImageInitialized;

    std::array<FrameSyncSlot, MaxFramesInFlight> Frames{};
    u32 CurrentFrameSlot = 0;
    u32 LastSubmittedFrameSlot = 0;
    u32 AcquiredSwapchainImageIndex = 0;
    bool FrameActive = false;
    bool SwapchainNeedsRecreate = false;

    f64 LastGpuFrameTimeMs = 0.0;
    std::vector<GpuPassTiming> LastGpuPassTimings;

    std::vector<BufferSlot> Buffers;
    std::vector<u32> FreeBufferIndices;

    std::vector<TextureSlot> Textures;
    std::vector<u32> FreeTextureIndices;

    std::vector<SamplerSlot> Samplers;
    std::vector<u32> FreeSamplerIndices;

    std::vector<ShaderSlot> Shaders;
    std::vector<u32> FreeShaderIndices;

    std::vector<PipelineSlot> Pipelines;
    std::vector<u32> FreePipelineIndices;

    mutable std::mutex ValidationMutex;
    ValidationStats Validation{};

    [[nodiscard]] const BufferSlot* FindBuffer(BufferHandle Handle) const noexcept {
        if (!Handle.IsValid() || Handle.Index >= Buffers.size()) {
            return nullptr;
        }
        const BufferSlot& Slot = Buffers[Handle.Index];
        return (Slot.Alive && Slot.Generation == Handle.Generation) ? &Slot : nullptr;
    }

    [[nodiscard]] const TextureSlot* FindTexture(TextureHandle Handle) const noexcept {
        if (!Handle.IsValid() || Handle.Index >= Textures.size()) {
            return nullptr;
        }
        const TextureSlot& Slot = Textures[Handle.Index];
        return (Slot.Alive && Slot.Generation == Handle.Generation) ? &Slot : nullptr;
    }

    [[nodiscard]] const SamplerSlot* FindSampler(SamplerHandle Handle) const noexcept {
        if (!Handle.IsValid() || Handle.Index >= Samplers.size()) {
            return nullptr;
        }
        const SamplerSlot& Slot = Samplers[Handle.Index];
        return (Slot.Alive && Slot.Generation == Handle.Generation) ? &Slot : nullptr;
    }

    [[nodiscard]] const ShaderSlot* FindShader(ShaderHandle Handle) const noexcept {
        if (!Handle.IsValid() || Handle.Index >= Shaders.size()) {
            return nullptr;
        }
        const ShaderSlot& Slot = Shaders[Handle.Index];
        return (Slot.Alive && Slot.Generation == Handle.Generation) ? &Slot : nullptr;
    }

    [[nodiscard]] const PipelineSlot* FindPipeline(GraphicsPipelineHandle Handle) const noexcept {
        if (!Handle.IsValid() || Handle.Index >= Pipelines.size()) {
            return nullptr;
        }
        const PipelineSlot& Slot = Pipelines[Handle.Index];
        return (Slot.Alive && Slot.Generation == Handle.Generation) ? &Slot : nullptr;
    }
};

struct Device::ImplState : DeviceImplState {};

}  // namespace plana::rhi
