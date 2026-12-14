#pragma once

#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "plana/core/Json.h"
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

// Thin Vulkan 1.3 RHI Device (Dynamic Rendering, Synchronization2, Bindless + Free-List,
// Timeline Semaphore Deferred Deletion, Compute, Indirect Draw, VMA, Headless + SDL3 Swapchain).
class Device {
public:
    static constexpr u32 InvalidBindlessIndex = 0xFFFFFFFFu;

    Device();
    ~Device();

    Device(const Device&) = delete;
    Device& operator=(const Device&) = delete;

    [[nodiscard]] bool Initialize(const DeviceConfig& Config);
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

    // Bindless descriptor registration & Timeline-deferred slot reclamation (Set 0):
    // Binding 0 = Sampler2D[]
    // Binding 1 = StorageBuffer[]
    // Binding 2 = SamplerCube[]
    // Binding 3 = Sampler2DArrayShadow[]
    // Binding 4 = RaytracingAccelerationStructure (only with ray query support; see SetSceneAccelerationStructure)
    [[nodiscard]] u32 RegisterBindlessTexture(TextureHandle Texture, SamplerHandle Sampler);
    void UpdateBindlessTexture(u32 BindlessIndex, TextureHandle Texture, SamplerHandle Sampler);
    void UnregisterBindlessTexture(u32 BindlessIndex);

    [[nodiscard]] u32 RegisterBindlessStorageBuffer(BufferHandle Buffer);
    void UnregisterBindlessStorageBuffer(u32 BindlessIndex);

    [[nodiscard]] u32 RegisterBindlessCubemap(TextureHandle CubemapTexture, SamplerHandle Sampler);
    void UnregisterBindlessCubemap(u32 BindlessIndex);

    [[nodiscard]] u32 RegisterBindlessShadowArray(TextureHandle DepthArrayTexture, SamplerHandle ComparisonSampler);
    void UnregisterBindlessShadowArray(u32 BindlessIndex);

    // Ray queries (only when GetProperties().SupportsRayQuery; otherwise these return invalid handles and do nothing).
    // A bottom-level structure is built once with CommandList::BuildBottomLevelAccelerationStructure; a top-level one
    // is rebuilt each frame with CommandList::BuildTopLevelAccelerationStructure.
    [[nodiscard]] AccelerationStructureHandle CreateBottomLevelAccelerationStructure(
        const BottomLevelGeometryDescription& Description
    );
    [[nodiscard]] AccelerationStructureHandle CreateTopLevelAccelerationStructure(
        u32 MaxInstances,
        std::string_view DebugName = {}
    );
    void DestroyAccelerationStructure(AccelerationStructureHandle Handle);
    // The top-level structure shaders trace against: set 0 binding 4 (`RaytracingAccelerationStructure`).
    void SetSceneAccelerationStructure(AccelerationStructureHandle TopLevel);

    // Reclaims retired GPU handles and Bindless descriptor slots whose Timeline Semaphore value
    // has completed on the GPU. Called automatically at BeginFrame(), ImmediateSubmit(),
    // WaitIdle().
    u32 CollectGarbage();
    [[nodiscard]] u32 GetPendingDeletionCount() const noexcept;
    [[nodiscard]] u32 GetFreeBindlessTextureSlotCount() const noexcept;

    // Synchronous one-shot command buffer execution with fence & timeline semaphore tracking.
    [[nodiscard]] bool ImmediateSubmit(const std::function<void(CommandList&)>& RecordFunction);

    // Frame-in-flight command recording and presentation.
    [[nodiscard]] bool BeginFrame(CommandList& OutCommand);
    [[nodiscard]] bool EndFrame(CommandList& Command);
    void CancelFrame() noexcept;
    [[nodiscard]] u32 GetCurrentFrameSlot() const noexcept;

    void WaitIdle();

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
