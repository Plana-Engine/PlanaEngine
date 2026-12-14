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
        return OwnerDevice != nullptr && NativeCommand != nullptr;
    }

    void PipelineBarriers(
        std::span<const BufferBarrier> BufferBarriers,
        std::span<const TextureBarrier> TextureBarriers
    );
    void TextureTransition(TextureHandle Texture, ResourceState Before, ResourceState After);
    void BufferTransition(BufferHandle Buffer, ResourceState Before, ResourceState After);

    void BeginRendering(const RenderingInfo& Info);
    void EndRendering();

    void SetViewportAndScissor(u32 Width, u32 Height, bool FlipViewportY = true);
    void SetScissorRect(i32 OffsetX, i32 OffsetY, u32 Width, u32 Height);
    // Viewport + scissor covering one rectangle of the render target (shadow atlas tiles).
    void SetViewportRect(i32 OffsetX, i32 OffsetY, u32 Width, u32 Height, bool FlipViewportY = true);

    void BindGraphicsPipeline(GraphicsPipelineHandle Pipeline);
    void BindComputePipeline(ComputePipelineHandle Pipeline);

    void BindVertexBuffer(BufferHandle Buffer, u64 OffsetBytes = 0);
    void BindIndexBufferU32(BufferHandle Buffer, u64 OffsetBytes = 0);

    void PushConstants(GraphicsPipelineHandle Pipeline, const void* Data, u32 SizeBytes, u32 OffsetBytes = 0);
    void PushComputeConstants(ComputePipelineHandle Pipeline, const void* Data, u32 SizeBytes, u32 OffsetBytes = 0);

    void Draw(u32 VertexCount, u32 InstanceCount = 1, u32 FirstVertex = 0, u32 FirstInstance = 0);
    void DrawIndexed(
        u32 IndexCount,
        u32 InstanceCount = 1,
        u32 FirstIndex = 0,
        i32 VertexOffset = 0,
        u32 FirstInstance = 0
    );

    void DrawIndexedIndirect(
        BufferHandle IndirectBuffer,
        u64 OffsetBytes,
        u32 DrawCount,
        u32 StrideBytes = sizeof(DrawIndexedIndirectCommand)
    );
    void DrawIndexedIndirectCount(
        BufferHandle IndirectBuffer,
        u64 OffsetBytes,
        BufferHandle CountBuffer,
        u64 CountOffsetBytes,
        u32 MaxDrawCount,
        u32 StrideBytes = sizeof(DrawIndexedIndirectCommand)
    );

    // Builds a bottom-level acceleration structure from its geometry, after every earlier write to that geometry.
    void BuildBottomLevelAccelerationStructure(AccelerationStructureHandle BottomLevel);
    // Rebuilds a top-level acceleration structure from Instances (at most its MaxInstances; instances whose
    // bottom-level structure is gone are left out). Waits for earlier builds and for the ray queries of earlier
    // frames, and makes the result visible to later compute and fragment shaders.
    void BuildTopLevelAccelerationStructure(
        AccelerationStructureHandle TopLevel,
        std::span<const AccelerationStructureInstance> Instances
    );

    void Dispatch(u32 GroupCountX, u32 GroupCountY = 1, u32 GroupCountZ = 1);

    void FillBufferU32(BufferHandle DestinationBuffer, u64 DestinationOffsetBytes, u64 SizeBytes, u32 Value);
    void CopyBuffer(
        BufferHandle SourceBuffer,
        BufferHandle DestinationBuffer,
        u64 SizeBytes,
        u64 SourceOffsetBytes = 0,
        u64 DestinationOffsetBytes = 0
    );
    void CopyBufferToTextureSubresource(
        BufferHandle SourceBuffer,
        u64 SourceOffsetBytes,
        TextureHandle DestinationTexture,
        u32 MipLevel,
        u32 ArrayLayer
    );
    void CopyTextureToBuffer(TextureHandle SourceTexture, BufferHandle DestinationBuffer);

    // Blits an offscreen color target (must be in TransferSource state) into the active swapchain
    // image and transitions the swapchain image to Present state.
    void BlitToSwapchain(TextureHandle SourceTexture);

    // Records Vulkan 1.3 Synchronization2 GPU timestamp scope outside render pass instances.
    void BeginGpuTimestampScope(std::string_view ScopeName);
    void EndGpuTimestampScope();

private:
    Device* OwnerDevice = nullptr;
    void* NativeCommand = nullptr;
};

}  // namespace plana::rhi
