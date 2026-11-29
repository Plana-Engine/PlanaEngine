#pragma once

#include <functional>
#include <memory>
#include <nlohmann/json_fwd.hpp>
#include <span>
#include <string>
#include <string_view>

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

// Thin Vulkan 1.3 RHI Device (Dynamic Rendering, Synchronization2, Bindless, Buffer Device Address,
// VMA, Headless Swapchain-less + SDL3 Swapchain).
class Device {
public:
    static constexpr u32 InvalidBindlessIndex = 0xFFFFFFFFu;

    Device();
    ~Device();

    Device(const Device&) = delete;
    Device& operator=(const Device&) = delete;

    bool Initialize(const DeviceConfig& Config);
    void Shutdown();

    [[nodiscard]] bool IsInitialized() const noexcept;
    [[nodiscard]] bool IsValidationEnabled() const noexcept;
    [[nodiscard]] bool HasSwapchain() const noexcept;

    [[nodiscard]] const DeviceProperties& GetProperties() const noexcept;
    [[nodiscard]] ValidationStats GetValidationStats() const;
    void ResetValidationStats();

    [[nodiscard]] u32 GetSwapchainWidth() const noexcept;
    [[nodiscard]] u32 GetSwapchainHeight() const noexcept;
    [[nodiscard]] Format GetSwapchainFormat() const noexcept;
    bool ResizeSwapchain(u32 Width, u32 Height);

    [[nodiscard]] BufferHandle CreateBuffer(const BufferDesc& Desc);
    void DestroyBuffer(BufferHandle Handle);
    [[nodiscard]] void* MapBuffer(BufferHandle Handle);
    void UnmapBuffer(BufferHandle Handle);
    bool UploadBufferData(BufferHandle DstBuffer, const void* Data, usize SizeBytes,
                          usize DstOffsetBytes = 0);
    bool ReadbackBufferData(BufferHandle SrcBuffer, void* OutData, usize SizeBytes,
                            usize SrcOffsetBytes = 0);
    [[nodiscard]] u64 GetBufferDeviceAddress(BufferHandle Handle) const noexcept;
    [[nodiscard]] u64 GetBufferSize(BufferHandle Handle) const noexcept;

    [[nodiscard]] TextureHandle CreateTexture(const TextureDesc& Desc);
    void DestroyTexture(TextureHandle Handle);
    bool UploadTextureData(TextureHandle DstTexture, const void* Pixels, usize SizeBytes,
                           ResourceState FinalState = ResourceState::ShaderRead);
    [[nodiscard]] TextureDesc GetTextureDesc(TextureHandle Handle) const;

    [[nodiscard]] SamplerHandle CreateSampler(const SamplerDesc& Desc);
    void DestroySampler(SamplerHandle Handle);

    [[nodiscard]] ShaderHandle CreateShader(std::span<const u32> SpirvWords, ShaderStage Stage,
                                            std::string_view EntryPoint = "main",
                                            std::string_view DebugName = {});
    void DestroyShader(ShaderHandle Handle);

    [[nodiscard]] GraphicsPipelineHandle CreateGraphicsPipeline(const GraphicsPipelineDesc& Desc);
    void DestroyGraphicsPipeline(GraphicsPipelineHandle Handle);

    // Bindless descriptor registration (Set 0: Binding 0 = CombinedImageSampler[], Binding 1 =
    // StorageBuffer[]).
    [[nodiscard]] u32 RegisterBindlessTexture(TextureHandle Texture, SamplerHandle Sampler);
    [[nodiscard]] u32 RegisterBindlessStorageBuffer(BufferHandle Buffer);

    // Synchronous one-shot command buffer execution with fence & timeline semaphore tracking.
    bool ImmediateSubmit(const std::function<void(CommandList&)>& RecordFn);

    // Frame-in-flight command recording and presentation.
    bool BeginFrame(CommandList& OutCmd);
    bool EndFrame(CommandList& Cmd);

    void WaitIdle();

    [[nodiscard]] u64 GetCompletedTimelineValue() const noexcept;
    [[nodiscard]] f64 GetLastGpuFrameTimeMs() const noexcept;
    [[nodiscard]] std::span<const GpuPassTiming> GetLastGpuPassTimings() const noexcept;
    [[nodiscard]] nlohmann::json Inspect() const;

private:
    friend class CommandList;
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::rhi
