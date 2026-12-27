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

#include <algorithm>
#include <array>
#include <bit>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "HandleTable.h"
#include "plana/core/Result.h"
#include "plana/rhi/Device.h"

namespace plana::rhi {

struct SyncAccessInfo {
    VkPipelineStageFlags2 StageMask = VK_PIPELINE_STAGE_2_NONE;
    VkAccessFlags2 AccessMask = VK_ACCESS_2_NONE;
    VkImageLayout ImageLayout = VK_IMAGE_LAYOUT_UNDEFINED;
};

[[nodiscard]] bool HasExtension(const std::vector<VkExtensionProperties>& Extensions, const char* Name);
[[nodiscard]] std::vector<VkExtensionProperties> EnumerateDeviceExtensions(VkPhysicalDevice PhysicalDevice);
// The Vulkan version, features and extensions the engine cannot do without.
[[nodiscard]] bool MeetsRequirements(VkPhysicalDevice Candidate, bool NeedsSwapchain);

[[nodiscard]] VkFormat ToVkFormat(Format PixelFormat) noexcept;
[[nodiscard]] Format FromVkFormat(VkFormat PixelFormat) noexcept;
[[nodiscard]] SyncAccessInfo MapResourceState(ResourceState State, bool IsDepth, bool IsSourceBarrier) noexcept;

struct BufferObject {
    VkBuffer Buffer = VK_NULL_HANDLE;
    VmaAllocation Allocation = VK_NULL_HANDLE;
    void* MappedData = nullptr;
    BufferDescription Description{};
    VkDeviceAddress DeviceAddress = 0;
};

struct SubresourceImageView {
    u32 MipLevel = 0;
    u32 ArrayLayer = 0;
    VkImageView View = VK_NULL_HANDLE;
};

struct TextureObject {
    VkImage Image = VK_NULL_HANDLE;
    VkImageView View = VK_NULL_HANDLE;
    VkImageView DepthOnlySampleView = VK_NULL_HANDLE;
    std::vector<SubresourceImageView> SubViews;
    VmaAllocation Allocation = VK_NULL_HANDLE;
    TextureDescription Description{};
    VkFormat NativeFormat = VK_FORMAT_UNDEFINED;
    VkImageAspectFlags AspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
};

struct SamplerObject {
    VkSampler Sampler = VK_NULL_HANDLE;
    SamplerDescription Description{};
};

struct ShaderObject {
    VkShaderModule Module = VK_NULL_HANDLE;
    ShaderStage Stage = ShaderStage::Vertex;
    std::string EntryPoint;
};

struct PipelineObject {
    VkPipeline Pipeline = VK_NULL_HANDLE;
    VkPipelineLayout Layout = VK_NULL_HANDLE;
    u32 PushConstantBytes = 0;
};

struct AccelerationStructureObject {
    VkAccelerationStructureKHR Structure = VK_NULL_HANDLE;
    VkDeviceAddress Address = 0;
    BufferHandle StorageBuffer{};
    BufferHandle ScratchBuffer{};
    bool IsTopLevel = false;
    BottomLevelDescription BottomLevel{};
    u32 MaxInstances = 0;
    std::array<BufferHandle, 2> InstanceBuffers{};
    std::array<u32, 2> BindlessInstances{Device::InvalidBindlessIndex, Device::InvalidBindlessIndex};
};

// One array of the descriptor set that every shader sees. An index into it is what shaders get in push constants.
struct BindlessTable {
    u32 Binding = 0;
    VkDescriptorType Type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    u32 Capacity = 0;
    std::vector<bool> Registered;
    std::vector<u32> FreeIndices;

    [[nodiscard]] bool IsRegistered(u32 Index) const noexcept {
        return Index < Registered.size() && Registered[Index];
    }
    [[nodiscard]] usize CountRegistered() const noexcept {
        return static_cast<usize>(std::ranges::count(Registered, true));
    }
};

struct BindlessSlot {
    BindlessTable* Table = nullptr;
    u32 Index = 0;
};

using RetiredObject = std::variant<
    BufferObject,
    TextureObject,
    SamplerObject,
    ShaderObject,
    PipelineObject,
    AccelerationStructureObject,
    BindlessSlot>;

// The GPU may still use the object until the timeline semaphore reaches the value.
struct PendingRelease {
    u64 RetireTimelineValue = 0;
    RetiredObject Object;
};

struct TimestampScopeRecord {
    std::string Name;
    u32 StartQuery = 0;
    u32 EndQuery = 0;
};

struct FrameSyncSlot {
    static constexpr u32 MaxTimestampQueries = 1024;

    VkCommandPool CommandPool = VK_NULL_HANDLE;
    VkCommandBuffer CommandBuffer = VK_NULL_HANDLE;
    VkFence InFlightFence = VK_NULL_HANDLE;
    VkSemaphore ImageAvailableSemaphore = VK_NULL_HANDLE;
    VkQueryPool TimestampPool = VK_NULL_HANDLE;
    u32 NextTimestampQuery = 0;
    std::optional<TimestampScopeRecord> OpenTimestampScope;
    std::vector<TimestampScopeRecord> TimestampScopes;
    bool HasUnreadTimestamps = false;
};

struct SwapchainImage {
    VkImage Image = VK_NULL_HANDLE;
    VkSemaphore RenderFinished = VK_NULL_HANDLE;
};

// Work recorded with Device::RecordBeforeFrame. Its command pool is reused once the GPU has passed RetireTimelineValue.
struct PreFrameBatch {
    VkCommandPool Pool = VK_NULL_HANDLE;
    VkCommandBuffer Command = VK_NULL_HANDLE;
    u64 RetireTimelineValue = 0;
};

struct DeviceImplState {
    static constexpr u32 MaxFramesInFlight = 2;

    explicit DeviceImplState(DeviceConfig InConfig)
        : Config(std::move(InConfig)) {}

    const DeviceConfig Config;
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

    std::vector<PreFrameBatch> PreFrameBatches;
    // The batch that is still recording and goes out with the next submit.
    std::optional<usize> OpenPreFrameBatch;
    u64 OpenPreFrameStagingBytes = 0;

    VkSemaphore TimelineSemaphore = VK_NULL_HANDLE;
    u64 NextTimelineValue = 0;

    VkDescriptorPool BindlessPool = VK_NULL_HANDLE;
    VkDescriptorSetLayout BindlessLayout = VK_NULL_HANDLE;
    VkDescriptorSet BindlessSet = VK_NULL_HANDLE;

    BindlessTable BindlessTextures{.Binding = 0};
    BindlessTable BindlessBuffers{.Binding = 1, .Type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER};
    BindlessTable BindlessCubemaps{.Binding = 2};
    BindlessTable BindlessShadowArrays{.Binding = 3};
    static constexpr u32 SceneAccelerationStructureBinding = 4;

    std::vector<PendingRelease> PendingReleases;
    u64 TotalGarbageCollected = 0;
    u64 WaitIdleCount = 0;
    u64 UploadCount = 0;

    VkSwapchainKHR Swapchain = VK_NULL_HANDLE;
    Format SwapchainFormat = Format::Undefined;
    u32 SwapchainWidth = 0;
    u32 SwapchainHeight = 0;
    std::vector<SwapchainImage> SwapchainImages;

    std::array<FrameSyncSlot, MaxFramesInFlight> Frames{};
    u32 CurrentFrameSlot = 0;
    u32 LastSubmittedFrameSlot = 0;
    std::optional<u32> AcquiredSwapchainImage;
    bool AcquiredImageReadyToPresent = false;
    bool FrameActive = false;
    bool SwapchainNeedsRecreate = false;
    bool DeviceLost = false;

    f64 LastGpuFrameTimeMs = 0.0;
    std::vector<GpuPassTiming> LastGpuPassTimings;
    bool ReportedMissingTimestamps = false;

    VkPipelineCache PipelineCache = VK_NULL_HANDLE;
    usize LoadedPipelineCacheBytes = 0;
    // Guards the file and SavedPipelineCacheBytes.
    std::mutex PipelineCacheFileMutex;
    usize SavedPipelineCacheBytes = 0;

    HandleTable<BufferHandle, BufferObject> Buffers;
    HandleTable<TextureHandle, TextureObject> Textures;
    HandleTable<SamplerHandle, SamplerObject> Samplers;
    HandleTable<ShaderHandle, ShaderObject> Shaders;
    HandleTable<GraphicsPipelineHandle, PipelineObject> GraphicsPipelines;
    HandleTable<ComputePipelineHandle, PipelineObject> ComputePipelines;
    HandleTable<AccelerationStructureHandle, AccelerationStructureObject> AccelerationStructures;
    u32 ScratchAlignmentBytes = 256;

    mutable std::mutex ValidationMutex;
    ValidationStats Validation{};

    [[nodiscard]] FrameSyncSlot& CurrentFrame() noexcept {
        return Frames[CurrentFrameSlot];
    }

    // The value the GPU has reached: everything that retired at it or before can go.
    [[nodiscard]] u64 GetCompletedTimelineValue() const noexcept {
        u64 Value = 0;
        if (TimelineSemaphore == VK_NULL_HANDLE ||
            vkGetSemaphoreCounterValue(LogicalDevice, TimelineSemaphore, &Value) != VK_SUCCESS) {
            return 0;
        }
        return Value;
    }

    // The value the timeline reaches when the GPU has finished all work recorded so far.
    [[nodiscard]] u64 GetSafeRetireTimelineValue() const noexcept {
        return FrameActive || OpenPreFrameBatch.has_value() ? (NextTimelineValue + 1ULL) : NextTimelineValue;
    }
};

struct Device::ImplState : DeviceImplState {
    using DeviceImplState::DeviceImplState;
};

[[nodiscard]] VkCompareOp ToVkCompareOp(CompareOp Op) noexcept;
[[nodiscard]] VkStencilOp ToVkStencilOp(StencilOp Op) noexcept;
[[nodiscard]] VkCullModeFlags ToVkCullMode(CullMode Mode) noexcept;
[[nodiscard]] VkPrimitiveTopology ToVkTopology(PrimitiveTopology Topology) noexcept;
[[nodiscard]] VkBufferUsageFlags ToVkBufferUsage(BufferUsage Usage) noexcept;
[[nodiscard]] VkImageUsageFlags ToVkImageUsage(TextureUsage Usage) noexcept;

[[nodiscard]] BufferHandle CreateBufferWithUsage(
    DeviceImplState& State,
    const BufferDescription& Description,
    VkBufferUsageFlags Usage
);

// A pool with the one command buffer that is recorded from it.
[[nodiscard]] core::Result<void> CreateCommands(
    const DeviceImplState& State,
    VkCommandPool& OutPool,
    VkCommandBuffer& OutCommand
);

// The name validation messages and RenderDoc show for the object.
template <typename VulkanHandle>
void SetDebugName(const DeviceImplState& State, VkObjectType Type, VulkanHandle Object, const std::string& Name) {
    if (vkSetDebugUtilsObjectNameEXT == nullptr || Name.empty()) {
        return;
    }
    const VkDebugUtilsObjectNameInfoEXT NameInfo{
        .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT,
        .objectType = Type,
        .objectHandle = std::bit_cast<u64>(Object),
        .pObjectName = Name.c_str(),
    };
    vkSetDebugUtilsObjectNameEXT(State.LogicalDevice, &NameInfo);
}

// Null when Vulkan refuses it.
[[nodiscard]] VkSemaphore CreateBinarySemaphore(const DeviceImplState& State);

void DestroySwapchain(DeviceImplState& State);
// The one place that gives the device up: after it the device submits no more work.
core::Error MarkDeviceLost(DeviceImplState& State, std::string_view FailedCall, VkResult Reason);

enum class SwapchainBuild : u8 {
    Ready,
    // The window has no area now, or changed size while the swapchain was made. Another try can work.
    TryAgain,
};
[[nodiscard]] core::Result<SwapchainBuild> CreateOrRecreateSwapchain(
    DeviceImplState& State,
    u32 RequestedWidth,
    u32 RequestedHeight
);

inline constexpr VkImageSubresourceRange FirstColorSubresource{
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .baseMipLevel = 0,
    .levelCount = 1,
    .baseArrayLayer = 0,
    .layerCount = 1,
};

void RecordImageBarrier(
    VkCommandBuffer Command,
    VkImage Image,
    const VkImageSubresourceRange& Range,
    const SyncAccessInfo& Source,
    const SyncAccessInfo& Destination
);

[[nodiscard]] constexpr u64 AlignUp(u64 Value, u64 Alignment) noexcept {
    return ((Value + Alignment - 1ULL) / Alignment) * Alignment;
}
[[nodiscard]] VkExtent3D GetMipExtent(const TextureDescription& Description, u32 MipLevel) noexcept;

[[nodiscard]] core::Result<void> CreatePipelineCache(DeviceImplState& State);

void DestroyObject(DeviceImplState& State, const RetiredObject& Object);
// Destroys the object as soon as the GPU can no longer use it, which may be now.
void Retire(DeviceImplState& State, RetiredObject Object);
u32 DestroyRetiredUpTo(DeviceImplState& State, u64 CompletedTimelineValue);

}  // namespace plana::rhi
