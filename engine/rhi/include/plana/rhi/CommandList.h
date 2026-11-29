#pragma once

#include <span>
#include <string_view>

#include "plana/core/Types.h"
#include "plana/rhi/RhiTypes.h"

namespace plana::rhi {

class Device;

// Thin command recording wrapper over a Vulkan 1.3 command buffer.
// No Vulkan SDK headers or Vk* types leak into public headers.
class CommandList {
public:
    CommandList() noexcept = default;
    CommandList(Device* InDevice, void* InCommandBuffer) noexcept;

    [[nodiscard]] bool IsValid() const noexcept {
        return OwnerDevice != nullptr && NativeCmd != nullptr;
    }

    void PipelineBarriers(std::span<const BufferBarrier> BufferBarriers,
                          std::span<const TextureBarrier> TextureBarriers);
    void TextureTransition(TextureHandle Texture, ResourceState Before, ResourceState After);
    void BufferTransition(BufferHandle Buffer, ResourceState Before, ResourceState After);

    void BeginRendering(const RenderingInfo& Info);
    void EndRendering();

    void SetViewportAndScissor(u32 Width, u32 Height, bool FlipViewportY = true);

    void BindGraphicsPipeline(GraphicsPipelineHandle Pipeline);
    void BindVertexBuffer(BufferHandle Buffer, u64 OffsetBytes = 0);
    void BindIndexBufferU32(BufferHandle Buffer, u64 OffsetBytes = 0);
    void PushConstants(GraphicsPipelineHandle Pipeline, const void* Data, u32 SizeBytes,
                       u32 OffsetBytes = 0);

    void Draw(u32 VertexCount, u32 InstanceCount = 1, u32 FirstVertex = 0, u32 FirstInstance = 0);
    void DrawIndexed(u32 IndexCount, u32 InstanceCount = 1, u32 FirstIndex = 0,
                     i32 VertexOffset = 0, u32 FirstInstance = 0);

    void CopyBuffer(BufferHandle SrcBuffer, BufferHandle DstBuffer, u64 SizeBytes,
                    u64 SrcOffsetBytes = 0, u64 DstOffsetBytes = 0);
    void CopyBufferToTexture(BufferHandle SrcBuffer, TextureHandle DstTexture);
    void CopyTextureToBuffer(TextureHandle SrcTexture, BufferHandle DstBuffer);

    // Blits an offscreen color target (must be in TransferSrc state) into the active swapchain
    // image and transitions the swapchain image to Present state.
    void BlitToSwapchain(TextureHandle SrcTexture);

    // Records Vulkan 1.3 Synchronization2 GPU timestamp scope outside render pass instances.
    void BeginGpuTimestampScope(std::string_view ScopeName);
    void EndGpuTimestampScope();

    [[nodiscard]] void* GetNativeHandle() const noexcept { return NativeCmd; }

private:
    Device* OwnerDevice = nullptr;
    void* NativeCmd = nullptr;
};

}  // namespace plana::rhi
