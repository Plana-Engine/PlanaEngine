#include "plana/rhi/CommandList.h"

#include <algorithm>
#include <vector>

#include "DeviceInternal.h"
#include "plana/core/Assert.h"

namespace plana::rhi {

CommandList::CommandList(Device* InDevice, void* InCommandBuffer) noexcept
    : OwnerDevice(InDevice)
    , NativeCommand(InCommandBuffer) {}

void CommandList::PipelineBarriers(
    std::span<const BufferBarrier> BufferBarriers,
    std::span<const TextureBarrier> TextureBarriers
) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    if (!IsValid() || (BufferBarriers.empty() && TextureBarriers.empty())) {
        return;
    }

    auto* Command = static_cast<VkCommandBuffer>(NativeCommand);
    const auto& State = *OwnerDevice->Impl;

    std::vector<VkBufferMemoryBarrier2> VkBufferBarriers;
    VkBufferBarriers.reserve(BufferBarriers.size());
    for (const BufferBarrier& Barrier : BufferBarriers) {
        const BufferSlot* Slot = State.FindBuffer(Barrier.Buffer);
        if (Slot == nullptr) {
            continue;
        }
        const SyncAccessInfo Source = MapResourceState(Barrier.Before, false, true);
        SyncAccessInfo Destination = MapResourceState(Barrier.After, false, false);
        if (Barrier.ExtraAfter != ResourceState::Undefined) {
            const SyncAccessInfo ExtraDestination = MapResourceState(Barrier.ExtraAfter, false, false);
            Destination.StageMask |= ExtraDestination.StageMask;
            Destination.AccessMask |= ExtraDestination.AccessMask;
        }

        VkBufferMemoryBarrier2 VkBarrier{};
        VkBarrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2;
        VkBarrier.srcStageMask = Source.StageMask;
        VkBarrier.srcAccessMask = Source.AccessMask;
        VkBarrier.dstStageMask = Destination.StageMask;
        VkBarrier.dstAccessMask = Destination.AccessMask;
        VkBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        VkBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        VkBarrier.buffer = Slot->Buffer;
        VkBarrier.offset = 0;
        VkBarrier.size = VK_WHOLE_SIZE;
        VkBufferBarriers.push_back(VkBarrier);
    }

    std::vector<VkImageMemoryBarrier2> VkImageBarriers;
    VkImageBarriers.reserve(TextureBarriers.size());
    for (const TextureBarrier& Barrier : TextureBarriers) {
        const TextureSlot* Slot = State.FindTexture(Barrier.Texture);
        if (Slot == nullptr) {
            continue;
        }
        const bool IsDepth = IsDepthFormat(Slot->Description.PixelFormat);
        SyncAccessInfo Source = MapResourceState(Barrier.Before, IsDepth, true);
        SyncAccessInfo Destination = MapResourceState(Barrier.After, IsDepth, false);
        if (HasStencilAspect(Slot->Description.PixelFormat)) {
            // Combined depth/stencil images transition both aspects together.
            const auto ToCombinedLayout = [](VkImageLayout Layout) noexcept {
                if (Layout == VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL) {
                    return VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
                }
                if (Layout == VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL) {
                    return VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
                }
                return Layout;
            };
            Source.ImageLayout = ToCombinedLayout(Source.ImageLayout);
            Destination.ImageLayout = ToCombinedLayout(Destination.ImageLayout);
        }

        const u32 TotalMips = std::max<u32>(1u, Slot->Description.MipLevels);
        const u32 BaseMip = std::min(Barrier.BaseMipLevel, TotalMips - 1u);
        const u32 MipCount = (Barrier.MipLevelCount == 0xFFFFFFFFu)
            ? (TotalMips - BaseMip)
            : std::max<u32>(1u, std::min(Barrier.MipLevelCount, TotalMips - BaseMip));
        const u32 TotalLayers = std::max<u32>(1u, Slot->Description.ArrayLayers);
        const u32 BaseLayer = std::min(Barrier.BaseArrayLayer, TotalLayers - 1u);
        const u32 LayerCount = (Barrier.ArrayLayerCount == 0xFFFFFFFFu)
            ? (TotalLayers - BaseLayer)
            : std::max<u32>(1u, std::min(Barrier.ArrayLayerCount, TotalLayers - BaseLayer));

        VkImageMemoryBarrier2 VkBarrier{};
        VkBarrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
        VkBarrier.srcStageMask = Source.StageMask;
        VkBarrier.srcAccessMask = Source.AccessMask;
        VkBarrier.dstStageMask = Destination.StageMask;
        VkBarrier.dstAccessMask = Destination.AccessMask;
        VkBarrier.oldLayout = Source.ImageLayout;
        VkBarrier.newLayout = Destination.ImageLayout;
        VkBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        VkBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        VkBarrier.image = Slot->Image;
        VkBarrier.subresourceRange.aspectMask = Slot->AspectMask;
        VkBarrier.subresourceRange.baseMipLevel = BaseMip;
        VkBarrier.subresourceRange.levelCount = MipCount;
        VkBarrier.subresourceRange.baseArrayLayer = BaseLayer;
        VkBarrier.subresourceRange.layerCount = LayerCount;
        VkImageBarriers.push_back(VkBarrier);
    }

    if (VkBufferBarriers.empty() && VkImageBarriers.empty()) {
        return;
    }

    VkDependencyInfo DependencyInfo{};
    DependencyInfo.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    DependencyInfo.bufferMemoryBarrierCount = static_cast<u32>(VkBufferBarriers.size());
    DependencyInfo.pBufferMemoryBarriers = VkBufferBarriers.data();
    DependencyInfo.imageMemoryBarrierCount = static_cast<u32>(VkImageBarriers.size());
    DependencyInfo.pImageMemoryBarriers = VkImageBarriers.data();

    vkCmdPipelineBarrier2(Command, &DependencyInfo);
}

void CommandList::TextureTransition(TextureHandle Texture, ResourceState Before, ResourceState After) {
    const std::array<TextureBarrier, 1> Barriers = {
        TextureBarrier{.Texture = Texture, .Before = Before, .After = After},
    };
    PipelineBarriers({}, Barriers);
}

void CommandList::BufferTransition(BufferHandle Buffer, ResourceState Before, ResourceState After) {
    const std::array<BufferBarrier, 1> Barriers = {
        BufferBarrier{.Buffer = Buffer, .Before = Before, .After = After},
    };
    PipelineBarriers(Barriers, {});
}

void CommandList::BeginRendering(const RenderingInfo& Info) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    auto* Command = static_cast<VkCommandBuffer>(NativeCommand);
    auto& State = *OwnerDevice->Impl;

    std::vector<VkRenderingAttachmentInfo> NativeColorAttachments;
    NativeColorAttachments.reserve(Info.ColorAttachments.size());
    for (const RenderAttachment& Attachment : Info.ColorAttachments) {
        TextureSlot* Slot = State.FindTextureMutable(Attachment.Texture);
        PLANA_ASSERT(Slot != nullptr, "Invalid color attachment TextureHandle");
        if (Slot == nullptr) {
            continue;
        }
        const bool NeedsSubView = Attachment.UseSubresource || Attachment.MipLevel > 0 || Attachment.ArrayLayer > 0 ||
            Slot->Description.Dimension != TextureDimension::Texture2D;
        const VkImageView TargetView = NeedsSubView
            ? Slot->GetOrCreateSubView(State.LogicalDevice, Attachment.MipLevel, Attachment.ArrayLayer)
            : Slot->View;

        VkRenderingAttachmentInfo NativeAttachment{};
        NativeAttachment.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        NativeAttachment.imageView = TargetView;
        NativeAttachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        NativeAttachment.loadOp = Attachment.LoadClear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        NativeAttachment.storeOp = Attachment.Store ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
        NativeAttachment.clearValue.color.float32[0] = Attachment.ClearColor.x;
        NativeAttachment.clearValue.color.float32[1] = Attachment.ClearColor.y;
        NativeAttachment.clearValue.color.float32[2] = Attachment.ClearColor.z;
        NativeAttachment.clearValue.color.float32[3] = Attachment.ClearColor.w;
        NativeColorAttachments.push_back(NativeAttachment);
    }

    VkRenderingAttachmentInfo DepthAttachment{};
    const VkRenderingAttachmentInfo* DepthPtr = nullptr;
    const VkRenderingAttachmentInfo* StencilPtr = nullptr;
    if (Info.HasDepthAttachment) {
        TextureSlot* DepthSlot = State.FindTextureMutable(Info.DepthAttachment.Texture);
        PLANA_ASSERT(DepthSlot != nullptr, "Invalid depth attachment TextureHandle");
        if (DepthSlot != nullptr) {
            const bool NeedsSubView = Info.DepthAttachment.UseSubresource || Info.DepthAttachment.MipLevel > 0 ||
                Info.DepthAttachment.ArrayLayer > 0 || DepthSlot->Description.Dimension != TextureDimension::Texture2D;
            const VkImageView TargetView = NeedsSubView ? DepthSlot->GetOrCreateSubView(
                                                              State.LogicalDevice,
                                                              Info.DepthAttachment.MipLevel,
                                                              Info.DepthAttachment.ArrayLayer
                                                          )
                                                        : DepthSlot->View;

            DepthAttachment.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
            DepthAttachment.imageView = TargetView;
            const bool HasStencil = HasStencilAspect(DepthSlot->Description.PixelFormat);
            DepthAttachment.imageLayout = HasStencil ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
                                                     : VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
            DepthAttachment.loadOp =
                Info.DepthAttachment.LoadClear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
            DepthAttachment.storeOp =
                Info.DepthAttachment.Store ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
            DepthAttachment.clearValue.depthStencil.depth = Info.DepthAttachment.ClearDepth;
            DepthAttachment.clearValue.depthStencil.stencil = Info.DepthAttachment.ClearStencil;
            DepthPtr = &DepthAttachment;
            if (HasStencil) {
                StencilPtr = &DepthAttachment;
            }
        }
    }

    VkRenderingInfo VkInfo{};
    VkInfo.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    VkInfo.renderArea.offset = {.x = 0, .y = 0};
    VkInfo.renderArea.extent = {.width = Info.RenderAreaWidth, .height = Info.RenderAreaHeight};
    VkInfo.layerCount = 1;
    VkInfo.colorAttachmentCount = static_cast<u32>(NativeColorAttachments.size());
    VkInfo.pColorAttachments = NativeColorAttachments.data();
    VkInfo.pDepthAttachment = DepthPtr;
    VkInfo.pStencilAttachment = StencilPtr;

    vkCmdBeginRendering(Command, &VkInfo);
}

void CommandList::EndRendering() {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    auto* Command = static_cast<VkCommandBuffer>(NativeCommand);
    vkCmdEndRendering(Command);
}

void CommandList::SetViewportAndScissor(u32 Width, u32 Height, bool FlipViewportY) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    auto* Command = static_cast<VkCommandBuffer>(NativeCommand);

    VkViewport Viewport{};
    Viewport.x = 0.0f;
    Viewport.width = static_cast<f32>(Width);
    if (FlipViewportY) {
        Viewport.y = static_cast<f32>(Height);
        Viewport.height = -static_cast<f32>(Height);
    } else {
        Viewport.y = 0.0f;
        Viewport.height = static_cast<f32>(Height);
    }
    Viewport.minDepth = 0.0f;
    Viewport.maxDepth = 1.0f;

    VkRect2D Scissor{};
    Scissor.offset = {.x = 0, .y = 0};
    Scissor.extent = {.width = Width, .height = Height};

    vkCmdSetViewport(Command, 0, 1, &Viewport);
    vkCmdSetScissor(Command, 0, 1, &Scissor);
}

void CommandList::SetViewportRect(i32 OffsetX, i32 OffsetY, u32 Width, u32 Height, bool FlipViewportY) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    auto* Command = static_cast<VkCommandBuffer>(NativeCommand);

    VkViewport Viewport{};
    Viewport.x = static_cast<f32>(OffsetX);
    Viewport.width = static_cast<f32>(Width);
    if (FlipViewportY) {
        Viewport.y = static_cast<f32>(OffsetY) + static_cast<f32>(Height);
        Viewport.height = -static_cast<f32>(Height);
    } else {
        Viewport.y = static_cast<f32>(OffsetY);
        Viewport.height = static_cast<f32>(Height);
    }
    Viewport.minDepth = 0.0f;
    Viewport.maxDepth = 1.0f;

    VkRect2D Scissor{};
    Scissor.offset = {.x = OffsetX, .y = OffsetY};
    Scissor.extent = {.width = Width, .height = Height};

    vkCmdSetViewport(Command, 0, 1, &Viewport);
    vkCmdSetScissor(Command, 0, 1, &Scissor);
}

void CommandList::SetScissorRect(i32 OffsetX, i32 OffsetY, u32 Width, u32 Height) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    auto* Command = static_cast<VkCommandBuffer>(NativeCommand);
    const i64 X0 = std::max<i64>(0, OffsetX);
    const i64 Y0 = std::max<i64>(0, OffsetY);
    const i64 X1 = std::max<i64>(X0, static_cast<i64>(OffsetX) + static_cast<i64>(Width));
    const i64 Y1 = std::max<i64>(Y0, static_cast<i64>(OffsetY) + static_cast<i64>(Height));
    VkRect2D Scissor{};
    Scissor.offset = {.x = static_cast<i32>(X0), .y = static_cast<i32>(Y0)};
    Scissor.extent = {
        .width = static_cast<u32>(X1 - X0),
        .height = static_cast<u32>(Y1 - Y0),
    };
    vkCmdSetScissor(Command, 0, 1, &Scissor);
}

void CommandList::BindGraphicsPipeline(GraphicsPipelineHandle Pipeline) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    auto* Command = static_cast<VkCommandBuffer>(NativeCommand);
    const auto& State = *OwnerDevice->Impl;
    const PipelineSlot* Slot = State.FindPipeline(Pipeline);
    PLANA_ASSERT(Slot != nullptr, "Invalid GraphicsPipelineHandle");
    if (Slot == nullptr) {
        return;
    }

    vkCmdBindPipeline(Command, VK_PIPELINE_BIND_POINT_GRAPHICS, Slot->Pipeline);
    if (State.BindlessSet != VK_NULL_HANDLE) {
        vkCmdBindDescriptorSets(
            Command,
            VK_PIPELINE_BIND_POINT_GRAPHICS,
            Slot->Layout,
            0,
            1,
            &State.BindlessSet,
            0,
            nullptr
        );
    }
}

void CommandList::BindComputePipeline(ComputePipelineHandle Pipeline) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    auto* Command = static_cast<VkCommandBuffer>(NativeCommand);
    const auto& State = *OwnerDevice->Impl;
    const ComputePipelineSlot* Slot = State.FindComputePipeline(Pipeline);
    PLANA_ASSERT(Slot != nullptr, "Invalid ComputePipelineHandle");
    if (Slot == nullptr) {
        return;
    }

    vkCmdBindPipeline(Command, VK_PIPELINE_BIND_POINT_COMPUTE, Slot->Pipeline);
    if (State.BindlessSet != VK_NULL_HANDLE) {
        vkCmdBindDescriptorSets(
            Command,
            VK_PIPELINE_BIND_POINT_COMPUTE,
            Slot->Layout,
            0,
            1,
            &State.BindlessSet,
            0,
            nullptr
        );
    }
}

void CommandList::BindVertexBuffer(BufferHandle Buffer, u64 OffsetBytes) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    auto* Command = static_cast<VkCommandBuffer>(NativeCommand);
    const BufferSlot* Slot = OwnerDevice->Impl->FindBuffer(Buffer);
    PLANA_ASSERT(Slot != nullptr, "Invalid vertex BufferHandle");
    if (Slot == nullptr) {
        return;
    }
    const std::array<VkBuffer, 1> VkBufs = {Slot->Buffer};
    const std::array<VkDeviceSize, 1> Offsets = {OffsetBytes};
    vkCmdBindVertexBuffers(Command, 0, 1, VkBufs.data(), Offsets.data());
}

void CommandList::BindIndexBufferU32(BufferHandle Buffer, u64 OffsetBytes) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    auto* Command = static_cast<VkCommandBuffer>(NativeCommand);
    const BufferSlot* Slot = OwnerDevice->Impl->FindBuffer(Buffer);
    PLANA_ASSERT(Slot != nullptr, "Invalid index BufferHandle");
    if (Slot == nullptr) {
        return;
    }
    vkCmdBindIndexBuffer(Command, Slot->Buffer, OffsetBytes, VK_INDEX_TYPE_UINT32);
}

void CommandList::PushConstants(GraphicsPipelineHandle Pipeline, const void* Data, u32 SizeBytes, u32 OffsetBytes) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    auto* Command = static_cast<VkCommandBuffer>(NativeCommand);
    const PipelineSlot* Slot = OwnerDevice->Impl->FindPipeline(Pipeline);
    PLANA_ASSERT(Slot != nullptr, "Invalid GraphicsPipelineHandle");
    if (Slot == nullptr || Data == nullptr || SizeBytes == 0) {
        return;
    }
    PLANA_ASSERT(
        OffsetBytes + SizeBytes <= Slot->PushConstantBytes,
        "PushConstants range exceeds pipeline layout push constant size"
    );
    vkCmdPushConstants(
        Command,
        Slot->Layout,
        VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
        OffsetBytes,
        SizeBytes,
        Data
    );
}

void CommandList::PushComputeConstants(
    ComputePipelineHandle Pipeline,
    const void* Data,
    u32 SizeBytes,
    u32 OffsetBytes
) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    auto* Command = static_cast<VkCommandBuffer>(NativeCommand);
    const ComputePipelineSlot* Slot = OwnerDevice->Impl->FindComputePipeline(Pipeline);
    PLANA_ASSERT(Slot != nullptr, "Invalid ComputePipelineHandle");
    if (Slot == nullptr || Data == nullptr || SizeBytes == 0) {
        return;
    }
    PLANA_ASSERT(
        OffsetBytes + SizeBytes <= Slot->PushConstantBytes,
        "PushComputeConstants range exceeds pipeline layout push constant size"
    );
    vkCmdPushConstants(Command, Slot->Layout, VK_SHADER_STAGE_COMPUTE_BIT, OffsetBytes, SizeBytes, Data);
}

void CommandList::Draw(u32 VertexCount, u32 InstanceCount, u32 FirstVertex, u32 FirstInstance) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    auto* Command = static_cast<VkCommandBuffer>(NativeCommand);
    vkCmdDraw(Command, VertexCount, InstanceCount, FirstVertex, FirstInstance);
}

void CommandList::DrawIndexed(u32 IndexCount, u32 InstanceCount, u32 FirstIndex, i32 VertexOffset, u32 FirstInstance) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    auto* Command = static_cast<VkCommandBuffer>(NativeCommand);
    vkCmdDrawIndexed(Command, IndexCount, InstanceCount, FirstIndex, VertexOffset, FirstInstance);
}

void CommandList::DrawIndexedIndirect(BufferHandle IndirectBuffer, u64 OffsetBytes, u32 DrawCount, u32 StrideBytes) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    if (DrawCount == 0) {
        return;
    }
    auto* Command = static_cast<VkCommandBuffer>(NativeCommand);
    const auto& State = *OwnerDevice->Impl;
    const BufferSlot* IndirectSlot = State.FindBuffer(IndirectBuffer);
    PLANA_ASSERT(IndirectSlot != nullptr, "Invalid IndirectBuffer in DrawIndexedIndirect");
    if (IndirectSlot == nullptr) {
        return;
    }

    if (State.Properties.SupportsMultiDrawIndirect || DrawCount == 1) {
        vkCmdDrawIndexedIndirect(Command, IndirectSlot->Buffer, OffsetBytes, DrawCount, StrideBytes);
    } else {
        for (u32 DrawIndex = 0; DrawIndex < DrawCount; ++DrawIndex) {
            vkCmdDrawIndexedIndirect(
                Command,
                IndirectSlot->Buffer,
                OffsetBytes + static_cast<u64>(DrawIndex) * StrideBytes,
                1,
                StrideBytes
            );
        }
    }
}

void CommandList::DrawIndexedIndirectCount(
    BufferHandle IndirectBuffer,
    u64 OffsetBytes,
    BufferHandle CountBuffer,
    u64 CountOffsetBytes,
    u32 MaxDrawCount,
    u32 StrideBytes
) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    if (MaxDrawCount == 0) {
        return;
    }
    auto* Command = static_cast<VkCommandBuffer>(NativeCommand);
    const auto& State = *OwnerDevice->Impl;
    const BufferSlot* IndirectSlot = State.FindBuffer(IndirectBuffer);
    const BufferSlot* CountSlot = State.FindBuffer(CountBuffer);
    PLANA_ASSERT(IndirectSlot != nullptr && CountSlot != nullptr, "Invalid buffer handle in DrawIndexedIndirectCount");
    if (IndirectSlot == nullptr || CountSlot == nullptr) {
        return;
    }

    if (State.Properties.SupportsDrawIndirectCount && vkCmdDrawIndexedIndirectCount != nullptr) {
        vkCmdDrawIndexedIndirectCount(
            Command,
            IndirectSlot->Buffer,
            OffsetBytes,
            CountSlot->Buffer,
            CountOffsetBytes,
            MaxDrawCount,
            StrideBytes
        );
    } else {
        DrawIndexedIndirect(IndirectBuffer, OffsetBytes, MaxDrawCount, StrideBytes);
    }
}

void CommandList::Dispatch(u32 GroupCountX, u32 GroupCountY, u32 GroupCountZ) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    if (GroupCountX == 0 || GroupCountY == 0 || GroupCountZ == 0) {
        return;
    }
    auto* Command = static_cast<VkCommandBuffer>(NativeCommand);
    vkCmdDispatch(Command, GroupCountX, GroupCountY, GroupCountZ);
}

void CommandList::FillBufferU32(BufferHandle DestinationBuffer, u64 DestinationOffsetBytes, u64 SizeBytes, u32 Value) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    if (SizeBytes == 0) {
        return;
    }
    auto* Command = static_cast<VkCommandBuffer>(NativeCommand);
    const BufferSlot* Destination = OwnerDevice->Impl->FindBuffer(DestinationBuffer);
    PLANA_ASSERT(Destination != nullptr, "Invalid DestinationBuffer in FillBufferU32");
    if (Destination == nullptr) {
        return;
    }
    vkCmdFillBuffer(Command, Destination->Buffer, DestinationOffsetBytes, SizeBytes, Value);
}

void CommandList::CopyBuffer(
    BufferHandle SourceBuffer,
    BufferHandle DestinationBuffer,
    u64 SizeBytes,
    u64 SourceOffsetBytes,
    u64 DestinationOffsetBytes
) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    auto* Command = static_cast<VkCommandBuffer>(NativeCommand);
    const auto& State = *OwnerDevice->Impl;
    const BufferSlot* Source = State.FindBuffer(SourceBuffer);
    const BufferSlot* Destination = State.FindBuffer(DestinationBuffer);
    PLANA_ASSERT(Source != nullptr && Destination != nullptr, "Invalid BufferHandle in CopyBuffer");
    if (Source == nullptr || Destination == nullptr || SizeBytes == 0) {
        return;
    }

    VkBufferCopy2 Region{};
    Region.sType = VK_STRUCTURE_TYPE_BUFFER_COPY_2;
    Region.srcOffset = SourceOffsetBytes;
    Region.dstOffset = DestinationOffsetBytes;
    Region.size = SizeBytes;

    VkCopyBufferInfo2 CopyInfo{};
    CopyInfo.sType = VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2;
    CopyInfo.srcBuffer = Source->Buffer;
    CopyInfo.dstBuffer = Destination->Buffer;
    CopyInfo.regionCount = 1;
    CopyInfo.pRegions = &Region;

    vkCmdCopyBuffer2(Command, &CopyInfo);
}

void CommandList::CopyBufferToTexture(BufferHandle SourceBuffer, TextureHandle DestinationTexture) {
    CopyBufferToTextureSubresource(SourceBuffer, 0, DestinationTexture, 0, 0);
}

void CommandList::CopyBufferToTextureSubresource(
    BufferHandle SourceBuffer,
    u64 SourceOffsetBytes,
    TextureHandle DestinationTexture,
    u32 MipLevel,
    u32 ArrayLayer
) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    auto* Command = static_cast<VkCommandBuffer>(NativeCommand);
    const auto& State = *OwnerDevice->Impl;
    const BufferSlot* Source = State.FindBuffer(SourceBuffer);
    const TextureSlot* Destination = State.FindTexture(DestinationTexture);
    PLANA_ASSERT(Source != nullptr && Destination != nullptr, "Invalid handle in CopyBufferToTextureSubresource");
    if (Source == nullptr || Destination == nullptr) {
        return;
    }

    const u32 MipWidth = std::max(1u, Destination->Description.Width >> MipLevel);
    const u32 MipHeight = std::max(1u, Destination->Description.Height >> MipLevel);
    const u32 MipDepth = (Destination->Description.Dimension == TextureDimension::Texture3D)
        ? std::max(1u, Destination->Description.Depth >> MipLevel)
        : 1u;

    VkBufferImageCopy2 Region{};
    Region.sType = VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2;
    Region.bufferOffset = SourceOffsetBytes;
    Region.bufferRowLength = 0;
    Region.bufferImageHeight = 0;
    Region.imageSubresource.aspectMask = Destination->AspectMask;
    Region.imageSubresource.mipLevel = MipLevel;
    Region.imageSubresource.baseArrayLayer = ArrayLayer;
    Region.imageSubresource.layerCount = 1;
    Region.imageOffset = {.x = 0, .y = 0, .z = 0};
    Region.imageExtent = {.width = MipWidth, .height = MipHeight, .depth = MipDepth};

    VkCopyBufferToImageInfo2 CopyInfo{};
    CopyInfo.sType = VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2;
    CopyInfo.srcBuffer = Source->Buffer;
    CopyInfo.dstImage = Destination->Image;
    CopyInfo.dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    CopyInfo.regionCount = 1;
    CopyInfo.pRegions = &Region;

    vkCmdCopyBufferToImage2(Command, &CopyInfo);
}

void CommandList::CopyTextureToBuffer(TextureHandle SourceTexture, BufferHandle DestinationBuffer) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    auto* Command = static_cast<VkCommandBuffer>(NativeCommand);
    const auto& State = *OwnerDevice->Impl;
    const TextureSlot* Source = State.FindTexture(SourceTexture);
    const BufferSlot* Destination = State.FindBuffer(DestinationBuffer);
    PLANA_ASSERT(Source != nullptr && Destination != nullptr, "Invalid handle in CopyTextureToBuffer");
    if (Source == nullptr || Destination == nullptr) {
        return;
    }

    VkBufferImageCopy2 Region{};
    Region.sType = VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2;
    Region.bufferOffset = 0;
    Region.bufferRowLength = 0;
    Region.bufferImageHeight = 0;
    Region.imageSubresource.aspectMask = Source->AspectMask;
    Region.imageSubresource.mipLevel = 0;
    Region.imageSubresource.baseArrayLayer = 0;
    Region.imageSubresource.layerCount = 1;
    Region.imageOffset = {.x = 0, .y = 0, .z = 0};
    Region.imageExtent = {
        .width = Source->Description.Width,
        .height = Source->Description.Height,
        .depth = Source->Description.Depth
    };

    VkCopyImageToBufferInfo2 CopyInfo{};
    CopyInfo.sType = VK_STRUCTURE_TYPE_COPY_IMAGE_TO_BUFFER_INFO_2;
    CopyInfo.srcImage = Source->Image;
    CopyInfo.srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    CopyInfo.dstBuffer = Destination->Buffer;
    CopyInfo.regionCount = 1;
    CopyInfo.pRegions = &Region;

    vkCmdCopyImageToBuffer2(Command, &CopyInfo);
}

void CommandList::BlitToSwapchain(TextureHandle SourceTexture) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    auto* Command = static_cast<VkCommandBuffer>(NativeCommand);
    auto& State = *OwnerDevice->Impl;
    if (State.Swapchain == VK_NULL_HANDLE || !State.FrameActive ||
        State.AcquiredSwapchainImageIndex >= State.SwapchainImages.size()) {
        return;
    }

    const TextureSlot* Source = State.FindTexture(SourceTexture);
    PLANA_ASSERT(Source != nullptr, "Invalid SourceTexture in BlitToSwapchain");
    if (Source == nullptr) {
        return;
    }

    const u32 ImageIndex = State.AcquiredSwapchainImageIndex;
    VkImage DestinationImage = State.SwapchainImages[ImageIndex];

    VkImageMemoryBarrier2 ToTransferDestination{};
    ToTransferDestination.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
    ToTransferDestination.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
    ToTransferDestination.srcAccessMask = VK_ACCESS_2_NONE;
    ToTransferDestination.dstStageMask = VK_PIPELINE_STAGE_2_BLIT_BIT;
    ToTransferDestination.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    ToTransferDestination.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    ToTransferDestination.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    ToTransferDestination.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ToTransferDestination.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ToTransferDestination.image = DestinationImage;
    ToTransferDestination.subresourceRange = {
        .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
        .baseMipLevel = 0,
        .levelCount = 1,
        .baseArrayLayer = 0,
        .layerCount = 1,
    };

    VkDependencyInfo PreDependency{};
    PreDependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    PreDependency.imageMemoryBarrierCount = 1;
    PreDependency.pImageMemoryBarriers = &ToTransferDestination;
    vkCmdPipelineBarrier2(Command, &PreDependency);

    VkImageBlit2 BlitRegion{};
    BlitRegion.sType = VK_STRUCTURE_TYPE_IMAGE_BLIT_2;
    BlitRegion.srcSubresource = {
        .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
        .mipLevel = 0,
        .baseArrayLayer = 0,
        .layerCount = 1,
    };
    BlitRegion.srcOffsets[0] = {.x = 0, .y = 0, .z = 0};
    BlitRegion.srcOffsets[1] = {
        .x = static_cast<i32>(Source->Description.Width),
        .y = static_cast<i32>(Source->Description.Height),
        .z = 1,
    };
    BlitRegion.dstSubresource = {
        .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
        .mipLevel = 0,
        .baseArrayLayer = 0,
        .layerCount = 1,
    };
    BlitRegion.dstOffsets[0] = {.x = 0, .y = 0, .z = 0};
    BlitRegion.dstOffsets[1] = {
        .x = static_cast<i32>(State.SwapchainWidth),
        .y = static_cast<i32>(State.SwapchainHeight),
        .z = 1,
    };

    VkBlitImageInfo2 BlitInfo{};
    BlitInfo.sType = VK_STRUCTURE_TYPE_BLIT_IMAGE_INFO_2;
    BlitInfo.srcImage = Source->Image;
    BlitInfo.srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    BlitInfo.dstImage = DestinationImage;
    BlitInfo.dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    BlitInfo.regionCount = 1;
    BlitInfo.pRegions = &BlitRegion;
    BlitInfo.filter = VK_FILTER_LINEAR;

    vkCmdBlitImage2(Command, &BlitInfo);

    VkImageMemoryBarrier2 ToPresent{};
    ToPresent.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
    ToPresent.srcStageMask = VK_PIPELINE_STAGE_2_BLIT_BIT;
    ToPresent.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    ToPresent.dstStageMask = VK_PIPELINE_STAGE_2_NONE;
    ToPresent.dstAccessMask = VK_ACCESS_2_NONE;
    ToPresent.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    ToPresent.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    ToPresent.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ToPresent.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ToPresent.image = DestinationImage;
    ToPresent.subresourceRange = {
        .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
        .baseMipLevel = 0,
        .levelCount = 1,
        .baseArrayLayer = 0,
        .layerCount = 1,
    };

    VkDependencyInfo PostDependency{};
    PostDependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    PostDependency.imageMemoryBarrierCount = 1;
    PostDependency.pImageMemoryBarriers = &ToPresent;
    vkCmdPipelineBarrier2(Command, &PostDependency);

    State.SwapchainImageInitialized[ImageIndex] = true;
}

void CommandList::BeginGpuTimestampScope(std::string_view ScopeName) {
    if (!IsValid()) {
        return;
    }
    auto& State = *OwnerDevice->Impl;
    if (!State.FrameActive || !State.Properties.SupportsTimestampQueries) {
        return;
    }

    FrameSyncSlot& Frame = State.Frames[State.CurrentFrameSlot];
    if (Frame.TimestampPool == VK_NULL_HANDLE || Frame.OpenScopeQuery != 0xFFFFFFFFu ||
        Frame.NextTimestampQuery + 2 > FrameSyncSlot::MaxTimestampQueries) {
        return;
    }

    auto* Command = static_cast<VkCommandBuffer>(NativeCommand);
    const u32 StartIndex = Frame.NextTimestampQuery++;
    Frame.OpenScopeQuery = StartIndex;
    Frame.OpenScopeName = std::string(ScopeName);
    vkCmdWriteTimestamp2(Command, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, Frame.TimestampPool, StartIndex);
}

void CommandList::EndGpuTimestampScope() {
    if (!IsValid()) {
        return;
    }
    auto& State = *OwnerDevice->Impl;
    if (!State.FrameActive || !State.Properties.SupportsTimestampQueries) {
        return;
    }

    FrameSyncSlot& Frame = State.Frames[State.CurrentFrameSlot];
    if (Frame.TimestampPool == VK_NULL_HANDLE || Frame.OpenScopeQuery == 0xFFFFFFFFu ||
        Frame.NextTimestampQuery >= FrameSyncSlot::MaxTimestampQueries) {
        Frame.OpenScopeQuery = 0xFFFFFFFFu;
        Frame.OpenScopeName.clear();
        return;
    }

    auto* Command = static_cast<VkCommandBuffer>(NativeCommand);
    const u32 EndIndex = Frame.NextTimestampQuery++;
    vkCmdWriteTimestamp2(Command, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, Frame.TimestampPool, EndIndex);

    Frame.TimestampScopes.push_back(
        TimestampScopeRecord{
            .Name = std::move(Frame.OpenScopeName),
            .StartQuery = Frame.OpenScopeQuery,
            .EndQuery = EndIndex,
        }
    );
    Frame.OpenScopeQuery = 0xFFFFFFFFu;
    Frame.OpenScopeName.clear();
}

}  // namespace plana::rhi
