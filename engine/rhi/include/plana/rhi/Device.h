#pragma once

#include <algorithm>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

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
    // Keeps what the driver compiled, so that the next start does not compile it again. Empty keeps nothing.
    std::filesystem::path PipelineCacheFile;
};

[[nodiscard]] constexpr u32 ChooseSwapchainImageCount(
    bool Fifo,
    u32 MinimumImages,
    u32 MaximumImages,
    u32 FramesInFlight
) {
    const u32 Required = std::max(MinimumImages, FramesInFlight);
    const u32 Desired = Fifo ? Required : Required + 1u;
    return MaximumImages == 0 ? Desired : std::min(Desired, MaximumImages);
}

enum class FrameStart : u8 {
    Recording,
    // The window has no picture to draw into now (minimized or changing size). The next frame tries again.
    Skipped,
};

// In the order of the descriptions; the handle of a pipeline that could not be made is not valid.
struct PipelineHandles {
    std::vector<GraphicsPipelineHandle> Graphics;
    std::vector<ComputePipelineHandle> Compute;
};

// Pipelines that all cores are making, because the driver compiles the shaders of each one, which takes long. Whoever
// drops it before it was finished drops the pipelines too; the device and the shaders have to be there until then.
class PipelineBuild {
public:
    ~PipelineBuild();
    PipelineBuild(const PipelineBuild&) = delete;
    PipelineBuild& operator=(const PipelineBuild&) = delete;
    PipelineBuild(PipelineBuild&&) noexcept;
    PipelineBuild& operator=(PipelineBuild&&) noexcept;

    [[nodiscard]] bool IsDone() const noexcept;

private:
    friend class Device;
    struct ImplState;
    explicit PipelineBuild(std::unique_ptr<ImplState> InImpl);

    std::unique_ptr<ImplState> Impl;
};

enum class FramePurpose : u8 {
    ForWindow,
    // Read back or built upon, whether or not a window shows it.
    Unseen,
};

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
    [[nodiscard]] GpuMemoryStats GetMemoryStats() const;
    [[nodiscard]] ValidationStats GetValidationStats() const;
    void ResetValidationStats();

    [[nodiscard]] u32 GetSwapchainWidth() const noexcept;
    [[nodiscard]] u32 GetSwapchainHeight() const noexcept;

    [[nodiscard]] BufferHandle CreateBuffer(const BufferDescription& Description);
    void DestroyBuffer(BufferHandle Handle);
    [[nodiscard]] void* MapBuffer(BufferHandle Handle);
    void UnmapBuffer(BufferHandle Handle);
    [[nodiscard]] bool UploadBufferBeforeFrame(
        BufferHandle DestinationBuffer,
        const void* Data,
        usize SizeBytes,
        usize DestinationOffsetBytes = 0
    );
    [[nodiscard]] bool ReadMappedBuffer(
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

    [[nodiscard]] PipelineBuild StartPipelines(
        std::span<const GraphicsPipelineDescription> Graphics,
        std::span<const ComputePipelineDescription> Compute
    );
    // Waits for those that are not done.
    [[nodiscard]] PipelineHandles FinishPipelines(PipelineBuild Build);
    [[nodiscard]] PipelineHandles CreatePipelines(
        std::span<const GraphicsPipelineDescription> Graphics,
        std::span<const ComputePipelineDescription> Compute
    ) {
        return FinishPipelines(StartPipelines(Graphics, Compute));
    }
    void DestroyGraphicsPipeline(GraphicsPipelineHandle Handle);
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
        const BottomLevelDescription& Description
    );
    [[nodiscard]] AccelerationStructureHandle CreateTopLevelAccelerationStructure(
        u32 MaxInstances,
        std::string_view DebugName = {}
    );
    void DestroyAccelerationStructure(AccelerationStructureHandle Handle);
    // The next build or refit reads the vertices there: one place for each geometry of the structure.
    void MoveBottomLevelVertices(AccelerationStructureHandle BottomLevel, std::span<const u32> FirstVertices);
    // The instances this frame builds the structure from, as a storage buffer: 16 words each, the first 12 a row-major
    // 3x4 transform. A compute shader may write those transforms before the build.
    [[nodiscard]] u32 GetInstanceBufferBindlessIndex(AccelerationStructureHandle TopLevel) const;
    void SetSceneAccelerationStructure(AccelerationStructureHandle TopLevel);

    u32 CollectGarbage();
    [[nodiscard]] u32 GetPendingDeletionCount() const noexcept;
    [[nodiscard]] u32 GetRecycledBindlessTextureSlotCount() const noexcept;

    // Records GPU work that runs before the frame being recorded, or before the next one between frames. Nothing waits
    // for it: a resource it uses may be destroyed right after, and a CPU readback of its result needs WaitIdle.
    [[nodiscard]] bool RecordBeforeFrame(const std::function<void(CommandList&)>& RecordFunction);

    // Skipped while the window is minimized, unless the frame is Unseen: such a frame does not reach the window then.
    [[nodiscard]] core::Result<FrameStart> BeginFrame(
        CommandList& OutCommand,
        FramePurpose Purpose = FramePurpose::ForWindow
    );
    [[nodiscard]] core::Result<void> EndFrame(CommandList& Command);
    void CancelFrame() noexcept;
    [[nodiscard]] u32 GetCurrentFrameSlot() const noexcept;

    void WaitIdle();
    [[nodiscard]] u64 GetWaitIdleCount() const noexcept;
    // Copies of new data into GPU-only buffers and textures. Writes to mapped memory do not count.
    [[nodiscard]] u64 GetUploadCount() const noexcept;

    [[nodiscard]] u64 GetCompletedTimelineValue() const noexcept;
    [[nodiscard]] u64 GetSafeRetireTimelineValue() const noexcept;
    [[nodiscard]] f64 GetLastGpuFrameTimeMs() const noexcept;
    [[nodiscard]] std::span<const GpuPassTiming> GetLastGpuPassTimings() const noexcept;
    [[nodiscard]] core::Json Inspect() const;

private:
    friend class CommandList;
    void AddStagingBytesAndWaitIfOverLimit(u64 AddedBytes);

    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::rhi
