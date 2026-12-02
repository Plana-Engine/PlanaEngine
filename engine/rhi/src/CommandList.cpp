#include "plana/rhi/CommandList.h"

#include <algorithm>
#include <vector>

#include "DeviceInternal.h"
#include "plana/core/Assert.h"

namespace plana::rhi {

CommandList::CommandList(Device* InDevice, void* InCommandBuffer) noexcept
    : OwnerDevice(InDevice)
    , NativeCmd(InCommandBuffer) {}

void CommandList::PipelineBarriers(
    std::span<const BufferBarrier> BufferBarriers,
    std::span<const TextureBarrier> TextureBarriers
) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    if (!IsValid() || (BufferBarriers.empty() && TextureBarriers.empty())) {
        return;
    }

    auto* Cmd = static_cast<VkCommandBuffer>(NativeCmd);
    const auto& State = *OwnerDevice->Impl;

    std::vector<VkBufferMemoryBarrier2> VkBufferBarriers;
    VkBufferBarriers.reserve(BufferBarriers.size());
    for (const BufferBarrier& Barrier : BufferBarriers) {
        const BufferSlot* Slot = State.FindBuffer(Barrier.Buffer);
        if (Slot == nullptr) {
            continue;
        }
        const SyncAccessInfo Src = MapResourceState(Barrier.Before, false, true);
        SyncAccessInfo Dst = MapResourceState(Barrier.After, false, false);
        if (Barrier.ExtraAfter != ResourceState::Undefined) {
            const SyncAccessInfo ExtraDst = MapResourceState(Barrier.ExtraAfter, false, false);
            Dst.StageMask |= ExtraDst.StageMask;
            Dst.AccessMask |= ExtraDst.AccessMask;
        }

        VkBufferMemoryBarrier2 VkBarrier{};
        VkBarrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2;
        VkBarrier.srcStageMask = Src.StageMask;
        VkBarrier.srcAccessMask = Src.AccessMask;
        VkBarrier.dstStageMask = Dst.StageMask;
        VkBarrier.dstAccessMask = Dst.AccessMask;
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
        const bool IsDepth = IsDepthFormat(Slot->Desc.PixelFormat);
        SyncAccessInfo Src = MapResourceState(Barrier.Before, IsDepth, true);
        SyncAccessInfo Dst = MapResourceState(Barrier.After, IsDepth, false);
        if (HasStencilAspect(Slot->Desc.PixelFormat)) {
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
            Src.ImageLayout = ToCombinedLayout(Src.ImageLayout);
            Dst.ImageLayout = ToCombinedLayout(Dst.ImageLayout);
        }

        const u32 TotalMips = std::max<u32>(1u, Slot->Desc.MipLevels);
        const u32 BaseMip = std::min(Barrier.BaseMipLevel, TotalMips - 1u);
        const u32 MipCount = (Barrier.MipLevelCount == 0xFFFFFFFFu)
            ? (TotalMips - BaseMip)
            : std::max<u32>(1u, std::min(Barrier.MipLevelCount, TotalMips - BaseMip));
        const u32 TotalLayers = std::max<u32>(1u, Slot->Desc.ArrayLayers);
        const u32 BaseLayer = std::min(Barrier.BaseArrayLayer, TotalLayers - 1u);
        const u32 LayerCount = (Barrier.ArrayLayerCount == 0xFFFFFFFFu)
            ? (TotalLayers - BaseLayer)
            : std::max<u32>(1u, std::min(Barrier.ArrayLayerCount, TotalLayers - BaseLayer));

        VkImageMemoryBarrier2 VkBarrier{};
        VkBarrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
        VkBarrier.srcStageMask = Src.StageMask;
        VkBarrier.srcAccessMask = Src.AccessMask;
        VkBarrier.dstStageMask = Dst.StageMask;
        VkBarrier.dstAccessMask = Dst.AccessMask;
        VkBarrier.oldLayout = Src.ImageLayout;
        VkBarrier.newLayout = Dst.ImageLayout;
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

    VkDependencyInfo DepInfo{};
    DepInfo.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    DepInfo.bufferMemoryBarrierCount = static_cast<u32>(VkBufferBarriers.size());
    DepInfo.pBufferMemoryBarriers = VkBufferBarriers.data();
    DepInfo.imageMemoryBarrierCount = static_cast<u32>(VkImageBarriers.size());
    DepInfo.pImageMemoryBarriers = VkImageBarriers.data();

    vkCmdPipelineBarrier2(Cmd, &DepInfo);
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
    auto* Cmd = static_cast<VkCommandBuffer>(NativeCmd);
    auto& State = *OwnerDevice->Impl;

    std::vector<VkRenderingAttachmentInfo> ColorAtts;
    ColorAtts.reserve(Info.ColorAttachments.size());
    for (const RenderAttachment& Att : Info.ColorAttachments) {
        TextureSlot* Slot = State.FindTextureMutable(Att.Texture);
        PLANA_ASSERT(Slot != nullptr, "Invalid color attachment TextureHandle");
        if (Slot == nullptr) {
            continue;
        }
        const bool NeedsSubView = Att.UseSubresource || Att.MipLevel > 0 || Att.ArrayLayer > 0 ||
            Slot->Desc.Dimension != TextureDimension::Tex2D;
        const VkImageView TargetView =
            NeedsSubView ? Slot->GetOrCreateSubView(State.LogicalDevice, Att.MipLevel, Att.ArrayLayer) : Slot->View;

        VkRenderingAttachmentInfo VkAtt{};
        VkAtt.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        VkAtt.imageView = TargetView;
        VkAtt.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        VkAtt.loadOp = Att.LoadClear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        VkAtt.storeOp = Att.Store ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
        VkAtt.clearValue.color.float32[0] = Att.ClearColor.x;
        VkAtt.clearValue.color.float32[1] = Att.ClearColor.y;
        VkAtt.clearValue.color.float32[2] = Att.ClearColor.z;
        VkAtt.clearValue.color.float32[3] = Att.ClearColor.w;
        ColorAtts.push_back(VkAtt);
    }

    VkRenderingAttachmentInfo DepthAtt{};
    const VkRenderingAttachmentInfo* DepthPtr = nullptr;
    const VkRenderingAttachmentInfo* StencilPtr = nullptr;
    if (Info.HasDepthAttachment) {
        TextureSlot* DepthSlot = State.FindTextureMutable(Info.DepthAttachment.Texture);
        PLANA_ASSERT(DepthSlot != nullptr, "Invalid depth attachment TextureHandle");
        if (DepthSlot != nullptr) {
            const bool NeedsSubView = Info.DepthAttachment.UseSubresource || Info.DepthAttachment.MipLevel > 0 ||
                Info.DepthAttachment.ArrayLayer > 0 || DepthSlot->Desc.Dimension != TextureDimension::Tex2D;
            const VkImageView TargetView = NeedsSubView ? DepthSlot->GetOrCreateSubView(
                                                              State.LogicalDevice,
                                                              Info.DepthAttachment.MipLevel,
                                                              Info.DepthAttachment.ArrayLayer
                                                          )
                                                        : DepthSlot->View;

            DepthAtt.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
            DepthAtt.imageView = TargetView;
            const bool HasStencil = HasStencilAspect(DepthSlot->Desc.PixelFormat);
            DepthAtt.imageLayout = HasStencil ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
                                              : VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
            DepthAtt.loadOp = Info.DepthAttachment.LoadClear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
            DepthAtt.storeOp =
                Info.DepthAttachment.Store ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
            DepthAtt.clearValue.depthStencil.depth = Info.DepthAttachment.ClearDepth;
            DepthAtt.clearValue.depthStencil.stencil = Info.DepthAttachment.ClearStencil;
            DepthPtr = &DepthAtt;
            if (HasStencil) {
                StencilPtr = &DepthAtt;
            }
        }
    }

    VkRenderingInfo VkInfo{};
    VkInfo.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    VkInfo.renderArea.offset = {.x = 0, .y = 0};
    VkInfo.renderArea.extent = {.width = Info.RenderAreaWidth, .height = Info.RenderAreaHeight};
    VkInfo.layerCount = 1;
    VkInfo.colorAttachmentCount = static_cast<u32>(ColorAtts.size());
    VkInfo.pColorAttachments = ColorAtts.data();
    VkInfo.pDepthAttachment = DepthPtr;
    VkInfo.pStencilAttachment = StencilPtr;

    vkCmdBeginRendering(Cmd, &VkInfo);
}

void CommandList::EndRendering() {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    auto* Cmd = static_cast<VkCommandBuffer>(NativeCmd);
    vkCmdEndRendering(Cmd);
}

void CommandList::SetViewportAndScissor(u32 Width, u32 Height, bool FlipViewportY) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    auto* Cmd = static_cast<VkCommandBuffer>(NativeCmd);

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

    vkCmdSetViewport(Cmd, 0, 1, &Viewport);
    vkCmdSetScissor(Cmd, 0, 1, &Scissor);
}

void CommandList::SetViewportRect(i32 OffsetX, i32 OffsetY, u32 Width, u32 Height, bool FlipViewportY) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    auto* Cmd = static_cast<VkCommandBuffer>(NativeCmd);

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

    vkCmdSetViewport(Cmd, 0, 1, &Viewport);
    vkCmdSetScissor(Cmd, 0, 1, &Scissor);
}

void CommandList::SetScissorRect(i32 OffsetX, i32 OffsetY, u32 Width, u32 Height) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    auto* Cmd = static_cast<VkCommandBuffer>(NativeCmd);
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
    vkCmdSetScissor(Cmd, 0, 1, &Scissor);
}

void CommandList::BindGraphicsPipeline(GraphicsPipelineHandle Pipeline) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    auto* Cmd = static_cast<VkCommandBuffer>(NativeCmd);
    const auto& State = *OwnerDevice->Impl;
    const PipelineSlot* Slot = State.FindPipeline(Pipeline);
    PLANA_ASSERT(Slot != nullptr, "Invalid GraphicsPipelineHandle");
    if (Slot == nullptr) {
        return;
    }

    vkCmdBindPipeline(Cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, Slot->Pipeline);
    if (State.BindlessSet != VK_NULL_HANDLE) {
        vkCmdBindDescriptorSets(
            Cmd,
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
    auto* Cmd = static_cast<VkCommandBuffer>(NativeCmd);
    const auto& State = *OwnerDevice->Impl;
    const ComputePipelineSlot* Slot = State.FindComputePipeline(Pipeline);
    PLANA_ASSERT(Slot != nullptr, "Invalid ComputePipelineHandle");
    if (Slot == nullptr) {
        return;
    }

    vkCmdBindPipeline(Cmd, VK_PIPELINE_BIND_POINT_COMPUTE, Slot->Pipeline);
    if (State.BindlessSet != VK_NULL_HANDLE) {
        vkCmdBindDescriptorSets(
            Cmd,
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
    auto* Cmd = static_cast<VkCommandBuffer>(NativeCmd);
    const BufferSlot* Slot = OwnerDevice->Impl->FindBuffer(Buffer);
    PLANA_ASSERT(Slot != nullptr, "Invalid vertex BufferHandle");
    if (Slot == nullptr) {
        return;
    }
    const std::array<VkBuffer, 1> VkBufs = {Slot->Buffer};
    const std::array<VkDeviceSize, 1> Offsets = {OffsetBytes};
    vkCmdBindVertexBuffers(Cmd, 0, 1, VkBufs.data(), Offsets.data());
}

void CommandList::BindIndexBufferU32(BufferHandle Buffer, u64 OffsetBytes) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    auto* Cmd = static_cast<VkCommandBuffer>(NativeCmd);
    const BufferSlot* Slot = OwnerDevice->Impl->FindBuffer(Buffer);
    PLANA_ASSERT(Slot != nullptr, "Invalid index BufferHandle");
    if (Slot == nullptr) {
        return;
    }
    vkCmdBindIndexBuffer(Cmd, Slot->Buffer, OffsetBytes, VK_INDEX_TYPE_UINT32);
}

void CommandList::PushConstants(GraphicsPipelineHandle Pipeline, const void* Data, u32 SizeBytes, u32 OffsetBytes) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    auto* Cmd = static_cast<VkCommandBuffer>(NativeCmd);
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
        Cmd,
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
    auto* Cmd = static_cast<VkCommandBuffer>(NativeCmd);
    const ComputePipelineSlot* Slot = OwnerDevice->Impl->FindComputePipeline(Pipeline);
    PLANA_ASSERT(Slot != nullptr, "Invalid ComputePipelineHandle");
    if (Slot == nullptr || Data == nullptr || SizeBytes == 0) {
        return;
    }
    PLANA_ASSERT(
        OffsetBytes + SizeBytes <= Slot->PushConstantBytes,
        "PushComputeConstants range exceeds pipeline layout push constant size"
    );
    vkCmdPushConstants(Cmd, Slot->Layout, VK_SHADER_STAGE_COMPUTE_BIT, OffsetBytes, SizeBytes, Data);
}

void CommandList::Draw(u32 VertexCount, u32 InstanceCount, u32 FirstVertex, u32 FirstInstance) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    auto* Cmd = static_cast<VkCommandBuffer>(NativeCmd);
    vkCmdDraw(Cmd, VertexCount, InstanceCount, FirstVertex, FirstInstance);
}

void CommandList::DrawIndexed(u32 IndexCount, u32 InstanceCount, u32 FirstIndex, i32 VertexOffset, u32 FirstInstance) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    auto* Cmd = static_cast<VkCommandBuffer>(NativeCmd);
    vkCmdDrawIndexed(Cmd, IndexCount, InstanceCount, FirstIndex, VertexOffset, FirstInstance);
}

void CommandList::DrawIndexedIndirect(BufferHandle IndirectBuffer, u64 OffsetBytes, u32 DrawCount, u32 StrideBytes) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    if (DrawCount == 0) {
        return;
    }
    auto* Cmd = static_cast<VkCommandBuffer>(NativeCmd);
    const auto& State = *OwnerDevice->Impl;
    const BufferSlot* Buf = State.FindBuffer(IndirectBuffer);
    PLANA_ASSERT(Buf != nullptr, "Invalid IndirectBuffer in DrawIndexedIndirect");
    if (Buf == nullptr) {
        return;
    }

    if (State.Properties.SupportsMultiDrawIndirect || DrawCount == 1) {
        vkCmdDrawIndexedIndirect(Cmd, Buf->Buffer, OffsetBytes, DrawCount, StrideBytes);
    } else {
        for (u32 DrawIdx = 0; DrawIdx < DrawCount; ++DrawIdx) {
            vkCmdDrawIndexedIndirect(
                Cmd,
                Buf->Buffer,
                OffsetBytes + static_cast<u64>(DrawIdx) * StrideBytes,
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
    auto* Cmd = static_cast<VkCommandBuffer>(NativeCmd);
    const auto& State = *OwnerDevice->Impl;
    const BufferSlot* IndBuf = State.FindBuffer(IndirectBuffer);
    const BufferSlot* CntBuf = State.FindBuffer(CountBuffer);
    PLANA_ASSERT(IndBuf != nullptr && CntBuf != nullptr, "Invalid buffer handle in DrawIndexedIndirectCount");
    if (IndBuf == nullptr || CntBuf == nullptr) {
        return;
    }

    if (State.Properties.SupportsDrawIndirectCount && vkCmdDrawIndexedIndirectCount != nullptr) {
        vkCmdDrawIndexedIndirectCount(
            Cmd,
            IndBuf->Buffer,
            OffsetBytes,
            CntBuf->Buffer,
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
    auto* Cmd = static_cast<VkCommandBuffer>(NativeCmd);
    vkCmdDispatch(Cmd, GroupCountX, GroupCountY, GroupCountZ);
}

void CommandList::FillBufferU32(BufferHandle DstBuffer, u64 DstOffsetBytes, u64 SizeBytes, u32 Value) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    if (SizeBytes == 0) {
        return;
    }
    auto* Cmd = static_cast<VkCommandBuffer>(NativeCmd);
    const BufferSlot* Dst = OwnerDevice->Impl->FindBuffer(DstBuffer);
    PLANA_ASSERT(Dst != nullptr, "Invalid DstBuffer in FillBufferU32");
    if (Dst == nullptr) {
        return;
    }
    vkCmdFillBuffer(Cmd, Dst->Buffer, DstOffsetBytes, SizeBytes, Value);
}

void CommandList::CopyBuffer(
    BufferHandle SrcBuffer,
    BufferHandle DstBuffer,
    u64 SizeBytes,
    u64 SrcOffsetBytes,
    u64 DstOffsetBytes
) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    auto* Cmd = static_cast<VkCommandBuffer>(NativeCmd);
    const auto& State = *OwnerDevice->Impl;
    const BufferSlot* Src = State.FindBuffer(SrcBuffer);
    const BufferSlot* Dst = State.FindBuffer(DstBuffer);
    PLANA_ASSERT(Src != nullptr && Dst != nullptr, "Invalid BufferHandle in CopyBuffer");
    if (Src == nullptr || Dst == nullptr || SizeBytes == 0) {
        return;
    }

    VkBufferCopy2 Region{};
    Region.sType = VK_STRUCTURE_TYPE_BUFFER_COPY_2;
    Region.srcOffset = SrcOffsetBytes;
    Region.dstOffset = DstOffsetBytes;
    Region.size = SizeBytes;

    VkCopyBufferInfo2 CopyInfo{};
    CopyInfo.sType = VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2;
    CopyInfo.srcBuffer = Src->Buffer;
    CopyInfo.dstBuffer = Dst->Buffer;
    CopyInfo.regionCount = 1;
    CopyInfo.pRegions = &Region;

    vkCmdCopyBuffer2(Cmd, &CopyInfo);
}

void CommandList::CopyBufferToTexture(BufferHandle SrcBuffer, TextureHandle DstTexture) {
    CopyBufferToTextureSubresource(SrcBuffer, 0, DstTexture, 0, 0);
}

void CommandList::CopyBufferToTextureSubresource(
    BufferHandle SrcBuffer,
    u64 SrcOffsetBytes,
    TextureHandle DstTexture,
    u32 MipLevel,
    u32 ArrayLayer
) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    auto* Cmd = static_cast<VkCommandBuffer>(NativeCmd);
    const auto& State = *OwnerDevice->Impl;
    const BufferSlot* Src = State.FindBuffer(SrcBuffer);
    const TextureSlot* Dst = State.FindTexture(DstTexture);
    PLANA_ASSERT(Src != nullptr && Dst != nullptr, "Invalid handle in CopyBufferToTextureSubresource");
    if (Src == nullptr || Dst == nullptr) {
        return;
    }

    const u32 MipWidth = std::max(1u, Dst->Desc.Width >> MipLevel);
    const u32 MipHeight = std::max(1u, Dst->Desc.Height >> MipLevel);
    const u32 MipDepth =
        (Dst->Desc.Dimension == TextureDimension::Tex3D) ? std::max(1u, Dst->Desc.Depth >> MipLevel) : 1u;

    VkBufferImageCopy2 Region{};
    Region.sType = VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2;
    Region.bufferOffset = SrcOffsetBytes;
    Region.bufferRowLength = 0;
    Region.bufferImageHeight = 0;
    Region.imageSubresource.aspectMask = Dst->AspectMask;
    Region.imageSubresource.mipLevel = MipLevel;
    Region.imageSubresource.baseArrayLayer = ArrayLayer;
    Region.imageSubresource.layerCount = 1;
    Region.imageOffset = {.x = 0, .y = 0, .z = 0};
    Region.imageExtent = {.width = MipWidth, .height = MipHeight, .depth = MipDepth};

    VkCopyBufferToImageInfo2 CopyInfo{};
    CopyInfo.sType = VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2;
    CopyInfo.srcBuffer = Src->Buffer;
    CopyInfo.dstImage = Dst->Image;
    CopyInfo.dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    CopyInfo.regionCount = 1;
    CopyInfo.pRegions = &Region;

    vkCmdCopyBufferToImage2(Cmd, &CopyInfo);
}

void CommandList::CopyTextureToBuffer(TextureHandle SrcTexture, BufferHandle DstBuffer) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    auto* Cmd = static_cast<VkCommandBuffer>(NativeCmd);
    const auto& State = *OwnerDevice->Impl;
    const TextureSlot* Src = State.FindTexture(SrcTexture);
    const BufferSlot* Dst = State.FindBuffer(DstBuffer);
    PLANA_ASSERT(Src != nullptr && Dst != nullptr, "Invalid handle in CopyTextureToBuffer");
    if (Src == nullptr || Dst == nullptr) {
        return;
    }

    VkBufferImageCopy2 Region{};
    Region.sType = VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2;
    Region.bufferOffset = 0;
    Region.bufferRowLength = 0;
    Region.bufferImageHeight = 0;
    Region.imageSubresource.aspectMask = Src->AspectMask;
    Region.imageSubresource.mipLevel = 0;
    Region.imageSubresource.baseArrayLayer = 0;
    Region.imageSubresource.layerCount = 1;
    Region.imageOffset = {.x = 0, .y = 0, .z = 0};
    Region.imageExtent = {.width = Src->Desc.Width, .height = Src->Desc.Height, .depth = Src->Desc.Depth};

    VkCopyImageToBufferInfo2 CopyInfo{};
    CopyInfo.sType = VK_STRUCTURE_TYPE_COPY_IMAGE_TO_BUFFER_INFO_2;
    CopyInfo.srcImage = Src->Image;
    CopyInfo.srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    CopyInfo.dstBuffer = Dst->Buffer;
    CopyInfo.regionCount = 1;
    CopyInfo.pRegions = &Region;

    vkCmdCopyImageToBuffer2(Cmd, &CopyInfo);
}

void CommandList::BlitToSwapchain(TextureHandle SrcTexture) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    auto* Cmd = static_cast<VkCommandBuffer>(NativeCmd);
    auto& State = *OwnerDevice->Impl;
    if (State.Swapchain == VK_NULL_HANDLE || !State.FrameActive ||
        State.AcquiredSwapchainImageIndex >= State.SwapchainImages.size()) {
        return;
    }

    const TextureSlot* Src = State.FindTexture(SrcTexture);
    PLANA_ASSERT(Src != nullptr, "Invalid SrcTexture in BlitToSwapchain");
    if (Src == nullptr) {
        return;
    }

    const u32 ImgIdx = State.AcquiredSwapchainImageIndex;
    VkImage DstImage = State.SwapchainImages[ImgIdx];

    VkImageMemoryBarrier2 ToTransferDst{};
    ToTransferDst.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
    ToTransferDst.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
    ToTransferDst.srcAccessMask = VK_ACCESS_2_NONE;
    ToTransferDst.dstStageMask = VK_PIPELINE_STAGE_2_BLIT_BIT;
    ToTransferDst.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    ToTransferDst.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    ToTransferDst.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    ToTransferDst.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ToTransferDst.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ToTransferDst.image = DstImage;
    ToTransferDst.subresourceRange = {
        .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
        .baseMipLevel = 0,
        .levelCount = 1,
        .baseArrayLayer = 0,
        .layerCount = 1,
    };

    VkDependencyInfo PreDep{};
    PreDep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    PreDep.imageMemoryBarrierCount = 1;
    PreDep.pImageMemoryBarriers = &ToTransferDst;
    vkCmdPipelineBarrier2(Cmd, &PreDep);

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
        .x = static_cast<i32>(Src->Desc.Width),
        .y = static_cast<i32>(Src->Desc.Height),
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
    BlitInfo.srcImage = Src->Image;
    BlitInfo.srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    BlitInfo.dstImage = DstImage;
    BlitInfo.dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    BlitInfo.regionCount = 1;
    BlitInfo.pRegions = &BlitRegion;
    BlitInfo.filter = VK_FILTER_LINEAR;

    vkCmdBlitImage2(Cmd, &BlitInfo);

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
    ToPresent.image = DstImage;
    ToPresent.subresourceRange = {
        .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
        .baseMipLevel = 0,
        .levelCount = 1,
        .baseArrayLayer = 0,
        .layerCount = 1,
    };

    VkDependencyInfo PostDep{};
    PostDep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    PostDep.imageMemoryBarrierCount = 1;
    PostDep.pImageMemoryBarriers = &ToPresent;
    vkCmdPipelineBarrier2(Cmd, &PostDep);

    State.SwapchainImageInitialized[ImgIdx] = true;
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

    auto* Cmd = static_cast<VkCommandBuffer>(NativeCmd);
    const u32 StartIdx = Frame.NextTimestampQuery++;
    Frame.OpenScopeQuery = StartIdx;
    Frame.OpenScopeName = std::string(ScopeName);
    vkCmdWriteTimestamp2(Cmd, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, Frame.TimestampPool, StartIdx);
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

    auto* Cmd = static_cast<VkCommandBuffer>(NativeCmd);
    const u32 EndIdx = Frame.NextTimestampQuery++;
    vkCmdWriteTimestamp2(Cmd, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, Frame.TimestampPool, EndIdx);

    Frame.TimestampScopes.push_back(
        TimestampScopeRecord{
            .Name = std::move(Frame.OpenScopeName),
            .StartQuery = Frame.OpenScopeQuery,
            .EndQuery = EndIdx,
        }
    );
    Frame.OpenScopeQuery = 0xFFFFFFFFu;
    Frame.OpenScopeName.clear();
}

}  // namespace plana::rhi
