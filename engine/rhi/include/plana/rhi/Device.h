#pragma once

#include <algorithm>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/rhi/CommandList.h"
#include "plana/rhi/RhiTypes.h"

namespace plana::platform {
class Platform;
}

namespace plana::rhi {

struct DeviceConfig {
    std::string ApplicationName = "PlanaEngine";
    bool EnableValidation = true;
    bool EnableSwapchain = false;
    bool EnableVSync = true;
    bool PreferSoftwareAdapter = false;
    platform::Platform* TargetPlatform = nullptr;
};

// Swapchain images to ask the surface for. FIFO queues every presentation, so it gets only the frames in flight;
// unlocked presentation keeps one spare image. A maximum of zero means the surface sets no upper bound.
[[nodiscard]] constexpr u32 GetSwapchainImageCount(
    bool Fifo,
    u32 MinimumImages,
    u32 MaximumImages,
    u32 FramesInFlight
) {
    const u32 Required = std::max(MinimumImages, FramesInFlight);
    const u32 Desired = Fifo ? Required : Required + 1u;
    return MaximumImages == 0 ? Desired : std::min(Desired, MaximumImages);
}

// Thin Vulkan 1.3 RHI Device (Dynamic Rendering, Synchronization2, Bindless + Free-List,
// Timeline Semaphore Deferred Deletion, Compute, Indirect Draw, VMA, Headless + SDL3 Swapchain).
class Device {
public:
    static constexpr u32 InvalidBindlessIndex = 0xFFFFFFFFu;

    Device();
    ~Device();

    Device(const Device&) = delete;
    Device& operator=(const Device&) = delete;

    [[nodiscard]] core::Result<void> Initialize(const DeviceConfig& Config);
    void Shutdown();

    [[nodiscard]] bool IsInitialized() const noexcept;
    [[nodiscard]] bool IsValidationEnabled() const noexcept;
    [[nodiscard]] bool HasSwapchain() const noexcept;

    [[nodiscard]] const DeviceProperties& GetProperties() const noexcept;
    [[nodiscard]] ValidationStats GetValidationStats() const;
    void ResetValidationStats();

    [[nodiscard]] u32 GetSwapchainWidth() const noexcept;
    [[nodiscard]] u32 GetSwapchainHeight() const noexcept;
    [[nodiscard]] bool ResizeSwapchain(u32 Width, u32 Height);

    [[nodiscard]] BufferHandle CreateBuffer(const BufferDescription& Description);
    void DestroyBuffer(BufferHandle Handle);
    [[nodiscard]] void* MapBuffer(BufferHandle Handle);
    void UnmapBuffer(BufferHandle Handle);
    [[nodiscard]] bool UploadBufferData(
        BufferHandle DestinationBuffer,
        const void* Data,
        usize SizeBytes,
        usize DestinationOffsetBytes = 0
    );
    [[nodiscard]] bool ReadbackBufferData(
        BufferHandle SourceBuffer,
        void* OutData,
        usize SizeBytes,
        usize SourceOffsetBytes = 0
    );
    [[nodiscard]] u64 GetBufferDeviceAddress(BufferHandle Handle) const noexcept;

    [[nodiscard]] TextureHandle CreateTexture(const TextureDescription& Description);
    void DestroyTexture(TextureHandle Handle);
    [[nodiscard]] bool UploadTextureData(
        TextureHandle DestinationTexture,
        const void* Pixels,
        usize SizeBytes,
        ResourceState FinalState = ResourceState::ShaderRead
    );
    [[nodiscard]] bool UploadTextureSubresources(
        TextureHandle DestinationTexture,
        std::span<const TextureUploadSlice> Slices,
        ResourceState FinalState = ResourceState::ShaderRead
    );
    [[nodiscard]] TextureDescription GetTextureDescription(TextureHandle Handle) const;

    [[nodiscard]] SamplerHandle CreateSampler(const SamplerDescription& Description);
    void DestroySampler(SamplerHandle Handle);

    [[nodiscard]] ShaderHandle CreateShader(
        std::span<const u32> SpirvWords,
        ShaderStage Stage,
        std::string_view EntryPoint = "main",
        std::string_view DebugName = {}
    );
    void DestroyShader(ShaderHandle Handle);

    [[nodiscard]] GraphicsPipelineHandle CreateGraphicsPipeline(const GraphicsPipelineDescription& Description);
    void DestroyGraphicsPipeline(GraphicsPipelineHandle Handle);

    [[nodiscard]] ComputePipelineHandle CreateComputePipeline(const ComputePipelineDescription& Description);
    void DestroyComputePipeline(ComputePipelineHandle Handle);

    [[nodiscard]] u32 RegisterBindlessTexture(TextureHandle Texture, SamplerHandle Sampler);
    void UpdateBindlessTexture(u32 BindlessIndex, TextureHandle Texture, SamplerHandle Sampler);
    void UnregisterBindlessTexture(u32 BindlessIndex);

    [[nodiscard]] u32 RegisterBindlessStorageBuffer(BufferHandle Buffer);
    void UnregisterBindlessStorageBuffer(u32 BindlessIndex);

    [[nodiscard]] u32 RegisterBindlessCubemap(TextureHandle CubemapTexture, SamplerHandle Sampler);
    void UnregisterBindlessCubemap(u32 BindlessIndex);

    [[nodiscard]] u32 RegisterBindlessShadowArray(TextureHandle DepthArrayTexture, SamplerHandle ComparisonSampler);
    void UnregisterBindlessShadowArray(u32 BindlessIndex);

    [[nodiscard]] AccelerationStructureHandle CreateBottomLevelAccelerationStructure(
        const BottomLevelGeometryDescription& Description
    );
    [[nodiscard]] AccelerationStructureHandle CreateTopLevelAccelerationStructure(
        u32 MaxInstances,
        std::string_view DebugName = {}
    );
    void DestroyAccelerationStructure(AccelerationStructureHandle Handle);
    void SetSceneAccelerationStructure(AccelerationStructureHandle TopLevel);

    u32 CollectGarbage();
    [[nodiscard]] u32 GetPendingDeletionCount() const noexcept;
    [[nodiscard]] u32 GetFreeBindlessTextureSlotCount() const noexcept;

    [[nodiscard]] bool ImmediateSubmit(const std::function<void(CommandList&)>& RecordFunction);

    [[nodiscard]] bool BeginFrame(CommandList& OutCommand);
    [[nodiscard]] bool EndFrame(CommandList& Command);
    void CancelFrame() noexcept;
    [[nodiscard]] u32 GetCurrentFrameSlot() const noexcept;

    // Stalls the CPU until the GPU finishes everything. Destroying resources and freeing bindless slots never needs it
    // (both wait for the frames that use them); only rewriting a descriptor that a frame in flight reads does.
    void WaitIdle();
    // How many times WaitIdle stalled since the device started.
    [[nodiscard]] u64 GetWaitIdleCount() const noexcept;

    [[nodiscard]] u64 GetCompletedTimelineValue() const noexcept;
    [[nodiscard]] u64 GetSafeRetireTimelineValue() const noexcept;
    [[nodiscard]] f64 GetLastGpuFrameTimeMs() const noexcept;
    [[nodiscard]] std::span<const GpuPassTiming> GetLastGpuPassTimings() const noexcept;
    [[nodiscard]] core::Json Inspect() const;

private:
    friend class CommandList;
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::rhi
