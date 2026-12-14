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

[[nodiscard]] VkFormat ToVkFormat(Format PixelFormat) noexcept;
[[nodiscard]] Format FromVkFormat(VkFormat PixelFormat) noexcept;
[[nodiscard]] SyncAccessInfo MapResourceState(ResourceState State, bool IsDepth, bool IsSourceBarrier) noexcept;

struct SubresourceImageView {
    u32 MipLevel = 0;
    u32 ArrayLayer = 0;
    VkImageView View = VK_NULL_HANDLE;
};

struct BufferSlot {
    VkBuffer Buffer = VK_NULL_HANDLE;
    VmaAllocation Allocation = VK_NULL_HANDLE;
    VmaAllocationInfo AllocationInfo{};
    BufferDescription Description{};
    VkDeviceAddress DeviceAddress = 0;
    u32 Generation = 1;
    bool Alive = false;
};

struct TextureSlot {
    VkImage Image = VK_NULL_HANDLE;
    VkImageView View = VK_NULL_HANDLE;
    // Depth-only view used for sampling combined depth/stencil images (VK_NULL_HANDLE otherwise).
    VkImageView DepthOnlySampleView = VK_NULL_HANDLE;
    std::vector<SubresourceImageView> SubViews;
    VmaAllocation Allocation = VK_NULL_HANDLE;
    TextureDescription Description{};
    VkFormat NativeFormat = VK_FORMAT_UNDEFINED;
    VkImageAspectFlags AspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    u32 Generation = 1;
    bool Alive = false;

    [[nodiscard]] VkImageView GetSampledView() const noexcept {
        return DepthOnlySampleView != VK_NULL_HANDLE ? DepthOnlySampleView : View;
    }

    [[nodiscard]] VkImageLayout GetSampledLayout() const noexcept {
        if (HasStencilAspect(Description.PixelFormat)) {
            return VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
        }
        return IsDepthFormat(Description.PixelFormat) ? VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL
                                                      : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }

    [[nodiscard]] VkImageView GetOrCreateSubView(VkDevice LogicalDevice, u32 MipLevel, u32 ArrayLayer) {
        for (const SubresourceImageView& Entry : SubViews) {
            if (Entry.MipLevel == MipLevel && Entry.ArrayLayer == ArrayLayer) {
                return Entry.View;
            }
        }

        VkImageViewCreateInfo ViewInfo{};
        ViewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ViewInfo.image = Image;
        ViewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ViewInfo.format = NativeFormat;
        ViewInfo.subresourceRange.aspectMask = AspectMask;
        ViewInfo.subresourceRange.baseMipLevel = MipLevel;
        ViewInfo.subresourceRange.levelCount = 1;
        ViewInfo.subresourceRange.baseArrayLayer = ArrayLayer;
        ViewInfo.subresourceRange.layerCount = 1;

        VkImageView CreatedView = VK_NULL_HANDLE;
        if (vkCreateImageView(LogicalDevice, &ViewInfo, nullptr, &CreatedView) != VK_SUCCESS) {
            return View;
        }
        SubViews.push_back(
            SubresourceImageView{
                .MipLevel = MipLevel,
                .ArrayLayer = ArrayLayer,
                .View = CreatedView,
            }
        );
        return CreatedView;
    }
};

struct SamplerSlot {
    VkSampler Sampler = VK_NULL_HANDLE;
    SamplerDescription Description{};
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

struct ComputePipelineSlot {
    VkPipeline Pipeline = VK_NULL_HANDLE;
    VkPipelineLayout Layout = VK_NULL_HANDLE;
    u32 PushConstantBytes = 0;
    std::string DebugName;
    u32 Generation = 1;
    bool Alive = false;
};

// A bottom- or top-level acceleration structure and the buffers it owns (destroyed with it).
struct AccelerationStructureSlot {
    VkAccelerationStructureKHR Structure = VK_NULL_HANDLE;
    VkDeviceAddress Address = 0;
    BufferHandle StorageBuffer{};
    BufferHandle ScratchBuffer{};
    bool IsTopLevel = false;
    // Bottom level: the geometry it is built from.
    BottomLevelGeometryDescription Geometry{};
    // Top level: instance records written by the host, one buffer per frame in flight.
    u32 MaxInstances = 0;
    std::array<BufferHandle, 2> InstanceBuffers{};
    u32 Generation = 1;
    bool Alive = false;
};

enum class DeferredResourceKind : u8 {
    Buffer = 0,
    Texture = 1,
    Sampler = 2,
    Shader = 3,
    Pipeline = 4,
    AccelerationStructure = 5,
};

struct DeferredDeletionEntry {
    u64 RetireTimelineValue = 0;
    DeferredResourceKind Kind = DeferredResourceKind::Buffer;
    VkBuffer Buffer = VK_NULL_HANDLE;
    VkImage Image = VK_NULL_HANDLE;
    VkImageView MainView = VK_NULL_HANDLE;
    std::vector<VkImageView> ExtraViews;
    VmaAllocation Allocation = VK_NULL_HANDLE;
    VkSampler Sampler = VK_NULL_HANDLE;
    VkShaderModule ShaderModule = VK_NULL_HANDLE;
    VkPipeline Pipeline = VK_NULL_HANDLE;
    VkPipelineLayout PipelineLayout = VK_NULL_HANDLE;
    VkAccelerationStructureKHR AccelerationStructure = VK_NULL_HANDLE;
};

enum class BindlessDomain : u8 {
    Texture2D = 0,
    StorageBuffer = 1,
    Cubemap = 2,
    ShadowArray = 3,
};

struct DeferredBindlessFreeEntry {
    u64 RetireTimelineValue = 0;
    BindlessDomain Domain = BindlessDomain::Texture2D;
    u32 SlotIndex = 0;
};

struct TimestampScopeRecord {
    std::string Name;
    u32 StartQuery = 0;
    u32 EndQuery = 0;
};

struct FrameSyncSlot {
    static constexpr u32 MaxTimestampQueries = 128;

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
    VkCommandBuffer ImmediateCommand = VK_NULL_HANDLE;
    VkFence ImmediateFence = VK_NULL_HANDLE;

    VkSemaphore TimelineSemaphore = VK_NULL_HANDLE;
    u64 NextTimelineValue = 0;

    VkDescriptorPool BindlessPool = VK_NULL_HANDLE;
    VkDescriptorSetLayout BindlessLayout = VK_NULL_HANDLE;
    VkDescriptorSet BindlessSet = VK_NULL_HANDLE;

    u32 MaxBindlessTextures = 0;
    u32 NextBindlessTextureSlot = 0;
    std::vector<u32> FreeBindlessTextureSlots;
    std::vector<u8> BindlessTextureAlive;

    u32 MaxBindlessBuffers = 0;
    u32 NextBindlessBufferSlot = 0;
    std::vector<u32> FreeBindlessBufferSlots;
    std::vector<u8> BindlessBufferAlive;

    u32 MaxBindlessCubemaps = 0;
    u32 NextBindlessCubemapSlot = 0;
    std::vector<u32> FreeBindlessCubemapSlots;
    std::vector<u8> BindlessCubemapAlive;

    u32 MaxBindlessShadowArrays = 0;
    u32 NextBindlessShadowArraySlot = 0;
    std::vector<u32> FreeBindlessShadowArraySlots;
    std::vector<u8> BindlessShadowArrayAlive;

    std::vector<DeferredDeletionEntry> PendingDeletions;
    std::vector<DeferredBindlessFreeEntry> PendingBindlessFrees;
    u64 TotalGarbageCollected = 0;

    VkSwapchainKHR Swapchain = VK_NULL_HANDLE;
    VkFormat SwapchainVkFormat = VK_FORMAT_UNDEFINED;
    Format SwapchainRhiFormat = Format::Undefined;
    u32 SwapchainWidth = 0;
    u32 SwapchainHeight = 0;
    std::vector<VkImage> SwapchainImages;
    std::vector<VkImageView> SwapchainViews;
    std::vector<VkSemaphore> SwapchainRenderFinishedSemaphores;
    // Per swapchain image: already moved to the present layout this frame (reset by BeginFrame, set by the blit
    // to the swapchain), so EndFrame adds its own transition only when nothing drew to the image.
    std::vector<bool> SwapchainImageReadyToPresent;

    std::array<FrameSyncSlot, MaxFramesInFlight> Frames{};
    u32 CurrentFrameSlot = 0;
    u32 LastSubmittedFrameSlot = 0;
    u32 AcquiredSwapchainImageIndex = 0;
    bool SwapchainImageAcquired = false;
    bool FrameActive = false;
    bool SwapchainNeedsRecreate = false;
    // Set when a queue submit fails: the fence it reset never signals, so BeginFrame and ImmediateSubmit refuse.
    bool DeviceLost = false;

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

    std::vector<ComputePipelineSlot> ComputePipelines;
    std::vector<u32> FreeComputePipelineIndices;

    std::vector<AccelerationStructureSlot> AccelerationStructures;
    std::vector<u32> FreeAccelerationStructureIndices;
    // VkPhysicalDeviceAccelerationStructurePropertiesKHR::minAccelerationStructureScratchOffsetAlignment.
    u32 ScratchAlignmentBytes = 256;

    mutable std::mutex ValidationMutex;
    ValidationStats Validation{};

    [[nodiscard]] u64 GetSafeRetireTimelineValue() const noexcept {
        return FrameActive ? (NextTimelineValue + 1ULL) : NextTimelineValue;
    }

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

    [[nodiscard]] TextureSlot* FindTextureMutable(TextureHandle Handle) noexcept {
        if (!Handle.IsValid() || Handle.Index >= Textures.size()) {
            return nullptr;
        }
        TextureSlot& Slot = Textures[Handle.Index];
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

    [[nodiscard]] const AccelerationStructureSlot* FindAccelerationStructure(
        AccelerationStructureHandle Handle
    ) const noexcept {
        if (!Handle.IsValid() || Handle.Index >= AccelerationStructures.size()) {
            return nullptr;
        }
        const AccelerationStructureSlot& Slot = AccelerationStructures[Handle.Index];
        return (Slot.Alive && Slot.Generation == Handle.Generation) ? &Slot : nullptr;
    }

    [[nodiscard]] const ComputePipelineSlot* FindComputePipeline(ComputePipelineHandle Handle) const noexcept {
        if (!Handle.IsValid() || Handle.Index >= ComputePipelines.size()) {
            return nullptr;
        }
        const ComputePipelineSlot& Slot = ComputePipelines[Handle.Index];
        return (Slot.Alive && Slot.Generation == Handle.Generation) ? &Slot : nullptr;
    }
};

struct Device::ImplState : DeviceImplState {};

// Shared by the Device*.cpp files, which split Device by responsibility.
[[nodiscard]] VkCompareOp ToVkCompareOp(CompareOp Op) noexcept;
[[nodiscard]] VkStencilOp ToVkStencilOp(StencilOp Op) noexcept;
[[nodiscard]] VkCullModeFlags ToVkCullMode(CullMode Mode) noexcept;
[[nodiscard]] VkPrimitiveTopology ToVkTopology(PrimitiveTopology Topology) noexcept;
[[nodiscard]] VkBufferUsageFlags ToVkBufferUsage(BufferUsage Usage) noexcept;
[[nodiscard]] VkImageUsageFlags ToVkImageUsage(TextureUsage Usage) noexcept;

// Device::CreateBuffer with Vulkan usage flags of its own (acceleration structure storage, which RHI users never ask
// for).
[[nodiscard]] BufferHandle CreateBufferWithUsage(
    DeviceImplState& State,
    const BufferDescription& Description,
    VkBufferUsageFlags Usage
);

void DestroySwapchainResources(DeviceImplState& State);
[[nodiscard]] bool CreateOrRecreateSwapchain(DeviceImplState& State, u32 RequestedWidth, u32 RequestedHeight);

void DestroyDeferredEntryNow(DeviceImplState& State, DeferredDeletionEntry& Entry);
u32 FlushDeferredGarbage(DeviceImplState& State, u64 CompletedTimelineValue, bool ForceAll);

}  // namespace plana::rhi
