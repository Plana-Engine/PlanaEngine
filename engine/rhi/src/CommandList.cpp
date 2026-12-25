#include "plana/rhi/CommandList.h"

#include <algorithm>
#include <optional>
#include <utility>
#include <vector>

#include "DeviceInternal.h"
#include "plana/core/Assert.h"
#include "plana/core/Log.h"

namespace plana::rhi {

namespace {

[[nodiscard]] VkBufferMemoryBarrier2 MakeBufferBarrier(const BufferBarrier& Barrier, const BufferObject& Buffer) {
    const SyncAccessInfo Source = MapResourceState(Barrier.Before, false, true);
    SyncAccessInfo Destination = MapResourceState(Barrier.After, false, false);
    if (Barrier.ExtraAfter != ResourceState::Undefined) {
        const SyncAccessInfo ExtraDestination = MapResourceState(Barrier.ExtraAfter, false, false);
        Destination.StageMask |= ExtraDestination.StageMask;
        Destination.AccessMask |= ExtraDestination.AccessMask;
    }
    return VkBufferMemoryBarrier2{
        .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
        .srcStageMask = Source.StageMask,
        .srcAccessMask = Source.AccessMask,
        .dstStageMask = Destination.StageMask,
        .dstAccessMask = Destination.AccessMask,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .buffer = Buffer.Buffer,
        .offset = 0,
        .size = VK_WHOLE_SIZE,
    };
}

[[nodiscard]] VkImageMemoryBarrier2 MakeImageBarrier(
    VkImage Image,
    const VkImageSubresourceRange& Range,
    const SyncAccessInfo& Source,
    const SyncAccessInfo& Destination
) {
    return VkImageMemoryBarrier2{
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = Source.StageMask,
        .srcAccessMask = Source.AccessMask,
        .dstStageMask = Destination.StageMask,
        .dstAccessMask = Destination.AccessMask,
        .oldLayout = Source.ImageLayout,
        .newLayout = Destination.ImageLayout,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = Image,
        .subresourceRange = Range,
    };
}

// The access of the state, with the layout that covers both aspects when the format has a stencil.
[[nodiscard]] SyncAccessInfo MapTextureState(ResourceState State, Format PixelFormat, bool IsSourceBarrier) {
    SyncAccessInfo Access = MapResourceState(State, IsDepthFormat(PixelFormat), IsSourceBarrier);
    if (HasStencilAspect(PixelFormat)) {
        if (Access.ImageLayout == VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL) {
            Access.ImageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        } else if (Access.ImageLayout == VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL) {
            Access.ImageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
        }
    }
    return Access;
}

// How many levels or layers a barrier covers. A count past the end, such as the default, means all that are left.
[[nodiscard]] u32 ClampCount(u32 Count, u32 Base, u32 Total) {
    return std::clamp(Count, 1u, Total - Base);
}

[[nodiscard]] VkImageMemoryBarrier2 MakeTextureBarrier(const TextureBarrier& Barrier, const TextureObject& Texture) {
    const TextureDescription& Description = Texture.Description;
    const u32 BaseMip = std::min(Barrier.BaseMipLevel, Description.MipLevels - 1u);
    const u32 BaseLayer = std::min(Barrier.BaseArrayLayer, Description.ArrayLayers - 1u);
    return MakeImageBarrier(
        Texture.Image,
        VkImageSubresourceRange{
            .aspectMask = Texture.AspectMask,
            .baseMipLevel = BaseMip,
            .levelCount = ClampCount(Barrier.MipLevelCount, BaseMip, Description.MipLevels),
            .baseArrayLayer = BaseLayer,
            .layerCount = ClampCount(Barrier.ArrayLayerCount, BaseLayer, Description.ArrayLayers),
        },
        MapTextureState(Barrier.Before, Description.PixelFormat, true),
        MapTextureState(Barrier.After, Description.PixelFormat, false)
    );
}

void RecordBarriers(
    VkCommandBuffer Command,
    std::span<const VkBufferMemoryBarrier2> BufferBarriers,
    std::span<const VkImageMemoryBarrier2> ImageBarriers
) {
    const VkDependencyInfo Dependency{
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .bufferMemoryBarrierCount = static_cast<u32>(BufferBarriers.size()),
        .pBufferMemoryBarriers = BufferBarriers.data(),
        .imageMemoryBarrierCount = static_cast<u32>(ImageBarriers.size()),
        .pImageMemoryBarriers = ImageBarriers.data(),
    };
    vkCmdPipelineBarrier2(Command, &Dependency);
}

[[nodiscard]] VkImageView GetOrCreateSubView(
    VkDevice LogicalDevice,
    TextureObject& Texture,
    u32 MipLevel,
    u32 ArrayLayer
) {
    const auto Existing = std::ranges::find_if(Texture.SubViews, [&](const SubresourceImageView& SubView) {
        return SubView.MipLevel == MipLevel && SubView.ArrayLayer == ArrayLayer;
    });
    if (Existing != Texture.SubViews.end()) {
        return Existing->View;
    }
    const VkImageViewCreateInfo ViewInfo{
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = Texture.Image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = Texture.NativeFormat,
        .subresourceRange = {
            .aspectMask = Texture.AspectMask,
            .baseMipLevel = MipLevel,
            .levelCount = 1,
            .baseArrayLayer = ArrayLayer,
            .layerCount = 1,
        },
    };
    SubresourceImageView Created{.MipLevel = MipLevel, .ArrayLayer = ArrayLayer};
    if (vkCreateImageView(LogicalDevice, &ViewInfo, nullptr, &Created.View) != VK_SUCCESS) {
        PLANA_LOG_ERROR(
            "vkCreateImageView failed for mip {} layer {} of '{}'",
            MipLevel,
            ArrayLayer,
            Texture.Description.DebugName
        );
        return Texture.View;
    }
    Texture.SubViews.push_back(Created);
    return Created.View;
}

[[nodiscard]] VkRenderingAttachmentInfo MakeAttachment(
    VkDevice LogicalDevice,
    const RenderAttachment& Attachment,
    TextureObject& Texture,
    VkImageLayout Layout
) {
    const bool NeedsSubView = Attachment.UseSubresource || Attachment.MipLevel > 0 || Attachment.ArrayLayer > 0 ||
        Texture.Description.Dimension != TextureDimension::Texture2D;
    VkImageView View = NeedsSubView
        ? GetOrCreateSubView(LogicalDevice, Texture, Attachment.MipLevel, Attachment.ArrayLayer)
        : Texture.View;
    return VkRenderingAttachmentInfo{
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = View,
        .imageLayout = Layout,
        .loadOp = Attachment.LoadClear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD,
        .storeOp = Attachment.Store ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE,
    };
}

[[nodiscard]] VkBufferImageCopy2 MakeBufferImageCopy(
    const TextureObject& Texture,
    u64 BufferOffsetBytes,
    u32 MipLevel,
    u32 ArrayLayer
) {
    return VkBufferImageCopy2{
        .sType = VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2,
        .bufferOffset = BufferOffsetBytes,
        .imageSubresource =
            {
                .aspectMask = Texture.AspectMask,
                .mipLevel = MipLevel,
                .baseArrayLayer = ArrayLayer,
                .layerCount = 1,
            },
        .imageExtent = GetMipExtent(Texture.Description, MipLevel),
    };
}

}  // namespace

void RecordImageBarrier(
    VkCommandBuffer Command,
    VkImage Image,
    const VkImageSubresourceRange& Range,
    const SyncAccessInfo& Source,
    const SyncAccessInfo& Destination
) {
    const VkImageMemoryBarrier2 Barrier = MakeImageBarrier(Image, Range, Source, Destination);
    RecordBarriers(Command, {}, {&Barrier, 1});
}

CommandList::CommandList(Device& InDevice, void* InCommandBuffer) noexcept
    : OwnerDevice(&InDevice)
    , NativeCommand(InCommandBuffer) {}

void CommandList::PipelineBarriers(
    std::span<const BufferBarrier> BufferBarriers,
    std::span<const TextureBarrier> TextureBarriers
) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    if (!IsValid()) {
        return;
    }
    const DeviceImplState& State = *OwnerDevice->Impl;

    std::vector<VkBufferMemoryBarrier2> NativeBufferBarriers;
    for (const BufferBarrier& Barrier : BufferBarriers) {
        if (const BufferObject* Buffer = State.Buffers.Find(Barrier.Buffer)) {
            NativeBufferBarriers.push_back(MakeBufferBarrier(Barrier, *Buffer));
        }
    }
    std::vector<VkImageMemoryBarrier2> NativeImageBarriers;
    for (const TextureBarrier& Barrier : TextureBarriers) {
        if (const TextureObject* Texture = State.Textures.Find(Barrier.Texture)) {
            NativeImageBarriers.push_back(MakeTextureBarrier(Barrier, *Texture));
        }
    }
    if (!NativeBufferBarriers.empty() || !NativeImageBarriers.empty()) {
        RecordBarriers(static_cast<VkCommandBuffer>(NativeCommand), NativeBufferBarriers, NativeImageBarriers);
    }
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
    DeviceImplState& State = *OwnerDevice->Impl;

    std::vector<VkRenderingAttachmentInfo> ColorAttachments;
    for (const RenderAttachment& Attachment : Info.ColorAttachments) {
        TextureObject* Texture = State.Textures.Find(Attachment.Texture);
        PLANA_ASSERT(Texture != nullptr, "Invalid color attachment TextureHandle");
        if (Texture == nullptr) {
            continue;
        }
        VkRenderingAttachmentInfo& Native = ColorAttachments.emplace_back(
            MakeAttachment(State.LogicalDevice, Attachment, *Texture, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL)
        );
        const core::Vec4& Clear = Attachment.ClearColor;
        Native.clearValue.color = {.float32 = {Clear.x, Clear.y, Clear.z, Clear.w}};
    }

    TextureObject* DepthTexture = Info.HasDepthAttachment ? State.Textures.Find(Info.DepthAttachment.Texture) : nullptr;
    PLANA_ASSERT(!Info.HasDepthAttachment || DepthTexture != nullptr, "Invalid depth attachment TextureHandle");
    const bool HasStencil = DepthTexture != nullptr && HasStencilAspect(DepthTexture->Description.PixelFormat);
    VkRenderingAttachmentInfo DepthAttachment{};
    if (DepthTexture != nullptr) {
        DepthAttachment = MakeAttachment(
            State.LogicalDevice,
            Info.DepthAttachment,
            *DepthTexture,
            HasStencil ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL
        );
        DepthAttachment.clearValue.depthStencil = {
            .depth = Info.DepthAttachment.ClearDepth,
            .stencil = Info.DepthAttachment.ClearStencil,
        };
    }

    const VkRenderingInfo NativeInfo{
        .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
        .renderArea = {.extent = {.width = Info.RenderAreaWidth, .height = Info.RenderAreaHeight}},
        .layerCount = 1,
        .colorAttachmentCount = static_cast<u32>(ColorAttachments.size()),
        .pColorAttachments = ColorAttachments.data(),
        .pDepthAttachment = DepthTexture != nullptr ? &DepthAttachment : nullptr,
        .pStencilAttachment = HasStencil ? &DepthAttachment : nullptr,
    };
    vkCmdBeginRendering(static_cast<VkCommandBuffer>(NativeCommand), &NativeInfo);
}

void CommandList::EndRendering() {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    auto* Command = static_cast<VkCommandBuffer>(NativeCommand);
    vkCmdEndRendering(Command);
}

void CommandList::SetSceneViewport(u32 Width, u32 Height) {
    SetSceneViewportRect(0, 0, Width, Height);
}

void CommandList::SetSceneViewportRect(i32 OffsetX, i32 OffsetY, u32 Width, u32 Height) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    // Vulkan's clip space points y down; the negative height turns the engine's y-up projections the right way round.
    const VkViewport Viewport{
        .x = static_cast<f32>(OffsetX),
        .y = static_cast<f32>(OffsetY) + static_cast<f32>(Height),
        .width = static_cast<f32>(Width),
        .height = -static_cast<f32>(Height),
        .minDepth = 0.0f,
        .maxDepth = 1.0f,
    };
    vkCmdSetViewport(static_cast<VkCommandBuffer>(NativeCommand), 0, 1, &Viewport);
    SetScissorRect(OffsetX, OffsetY, Width, Height);
}

void CommandList::SetFullscreenViewport(u32 Width, u32 Height) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    const VkViewport Viewport{
        .x = 0.0f,
        .y = 0.0f,
        .width = static_cast<f32>(Width),
        .height = static_cast<f32>(Height),
        .minDepth = 0.0f,
        .maxDepth = 1.0f,
    };
    vkCmdSetViewport(static_cast<VkCommandBuffer>(NativeCommand), 0, 1, &Viewport);
    SetScissorRect(0, 0, Width, Height);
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
    const PipelineObject* Found = State.GraphicsPipelines.Find(Pipeline);
    PLANA_ASSERT(Found != nullptr, "Invalid GraphicsPipelineHandle");
    if (Found == nullptr) {
        return;
    }

    vkCmdBindPipeline(Command, VK_PIPELINE_BIND_POINT_GRAPHICS, Found->Pipeline);
    vkCmdBindDescriptorSets(
        Command,
        VK_PIPELINE_BIND_POINT_GRAPHICS,
        Found->Layout,
        0,
        1,
        &State.BindlessSet,
        0,
        nullptr
    );
}

void CommandList::BindComputePipeline(ComputePipelineHandle Pipeline) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    auto* Command = static_cast<VkCommandBuffer>(NativeCommand);
    const auto& State = *OwnerDevice->Impl;
    const PipelineObject* Found = State.ComputePipelines.Find(Pipeline);
    PLANA_ASSERT(Found != nullptr, "Invalid ComputePipelineHandle");
    if (Found == nullptr) {
        return;
    }

    vkCmdBindPipeline(Command, VK_PIPELINE_BIND_POINT_COMPUTE, Found->Pipeline);
    vkCmdBindDescriptorSets(
        Command,
        VK_PIPELINE_BIND_POINT_COMPUTE,
        Found->Layout,
        0,
        1,
        &State.BindlessSet,
        0,
        nullptr
    );
}

void CommandList::BindVertexBuffer(BufferHandle Buffer, u64 OffsetBytes) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    auto* Command = static_cast<VkCommandBuffer>(NativeCommand);
    const BufferObject* Found = OwnerDevice->Impl->Buffers.Find(Buffer);
    PLANA_ASSERT(Found != nullptr, "Invalid vertex BufferHandle");
    if (Found == nullptr) {
        return;
    }
    const std::array<VkBuffer, 1> VkBufs = {Found->Buffer};
    const std::array<VkDeviceSize, 1> Offsets = {OffsetBytes};
    vkCmdBindVertexBuffers(Command, 0, 1, VkBufs.data(), Offsets.data());
}

void CommandList::BindIndexBufferU32(BufferHandle Buffer, u64 OffsetBytes) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    auto* Command = static_cast<VkCommandBuffer>(NativeCommand);
    const BufferObject* Found = OwnerDevice->Impl->Buffers.Find(Buffer);
    PLANA_ASSERT(Found != nullptr, "Invalid index BufferHandle");
    if (Found == nullptr) {
        return;
    }
    vkCmdBindIndexBuffer(Command, Found->Buffer, OffsetBytes, VK_INDEX_TYPE_UINT32);
}

void CommandList::PushConstants(GraphicsPipelineHandle Pipeline, const void* Data, u32 SizeBytes, u32 OffsetBytes) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    auto* Command = static_cast<VkCommandBuffer>(NativeCommand);
    const PipelineObject* Found = OwnerDevice->Impl->GraphicsPipelines.Find(Pipeline);
    PLANA_ASSERT(Found != nullptr, "Invalid GraphicsPipelineHandle");
    if (Found == nullptr || Data == nullptr || SizeBytes == 0) {
        return;
    }
    PLANA_ASSERT(
        OffsetBytes + SizeBytes <= Found->PushConstantBytes,
        "PushConstants range exceeds pipeline layout push constant size"
    );
    vkCmdPushConstants(
        Command,
        Found->Layout,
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
    const PipelineObject* Found = OwnerDevice->Impl->ComputePipelines.Find(Pipeline);
    PLANA_ASSERT(Found != nullptr, "Invalid ComputePipelineHandle");
    if (Found == nullptr || Data == nullptr || SizeBytes == 0) {
        return;
    }
    PLANA_ASSERT(
        OffsetBytes + SizeBytes <= Found->PushConstantBytes,
        "PushComputeConstants range exceeds pipeline layout push constant size"
    );
    vkCmdPushConstants(Command, Found->Layout, VK_SHADER_STAGE_COMPUTE_BIT, OffsetBytes, SizeBytes, Data);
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
    const BufferObject* Indirect = State.Buffers.Find(IndirectBuffer);
    PLANA_ASSERT(Indirect != nullptr, "Invalid IndirectBuffer in DrawIndexedIndirect");
    if (Indirect == nullptr) {
        return;
    }

    if (State.Properties.SupportsMultiDrawIndirect || DrawCount == 1) {
        vkCmdDrawIndexedIndirect(Command, Indirect->Buffer, OffsetBytes, DrawCount, StrideBytes);
    } else {
        for (u32 DrawIndex = 0; DrawIndex < DrawCount; ++DrawIndex) {
            vkCmdDrawIndexedIndirect(
                Command,
                Indirect->Buffer,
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
    const BufferObject* Indirect = State.Buffers.Find(IndirectBuffer);
    const BufferObject* Count = State.Buffers.Find(CountBuffer);
    PLANA_ASSERT(Indirect != nullptr && Count != nullptr, "Invalid buffer handle in DrawIndexedIndirectCount");
    if (Indirect == nullptr || Count == nullptr) {
        return;
    }

    if (State.Properties.SupportsDrawIndirectCount && vkCmdDrawIndexedIndirectCount != nullptr) {
        vkCmdDrawIndexedIndirectCount(
            Command,
            Indirect->Buffer,
            OffsetBytes,
            Count->Buffer,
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
    const BufferObject* Destination = OwnerDevice->Impl->Buffers.Find(DestinationBuffer);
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
    const BufferObject* Source = State.Buffers.Find(SourceBuffer);
    const BufferObject* Destination = State.Buffers.Find(DestinationBuffer);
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
    const BufferObject* Source = State.Buffers.Find(SourceBuffer);
    const TextureObject* Destination = State.Textures.Find(DestinationTexture);
    PLANA_ASSERT(Source != nullptr && Destination != nullptr, "Invalid handle in CopyBufferToTextureSubresource");
    if (Source == nullptr || Destination == nullptr) {
        return;
    }

    const VkBufferImageCopy2 Region = MakeBufferImageCopy(*Destination, SourceOffsetBytes, MipLevel, ArrayLayer);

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
    const TextureObject* Source = State.Textures.Find(SourceTexture);
    const BufferObject* Destination = State.Buffers.Find(DestinationBuffer);
    PLANA_ASSERT(Source != nullptr && Destination != nullptr, "Invalid handle in CopyTextureToBuffer");
    if (Source == nullptr || Destination == nullptr) {
        return;
    }

    const VkBufferImageCopy2 Region = MakeBufferImageCopy(*Source, 0, 0, 0);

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
    DeviceImplState& State = *OwnerDevice->Impl;
    if (!State.FrameActive || !State.AcquiredSwapchainImage.has_value()) {
        return;
    }

    const TextureObject* Source = State.Textures.Find(SourceTexture);
    PLANA_ASSERT(Source != nullptr, "Invalid SourceTexture in BlitToSwapchain");
    if (Source == nullptr) {
        return;
    }

    VkImage Destination = State.SwapchainImages[*State.AcquiredSwapchainImage].Image;
    const SyncAccessInfo BlitTarget{
        .StageMask = VK_PIPELINE_STAGE_2_BLIT_BIT,
        .AccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
        .ImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
    };
    RecordImageBarrier(
        Command,
        Destination,
        FirstColorSubresource,
        SyncAccessInfo{.StageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT},
        BlitTarget
    );

    const VkImageSubresourceLayers FirstColorLayer{
        .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
        .mipLevel = 0,
        .baseArrayLayer = 0,
        .layerCount = 1,
    };
    const auto MakeCorner = [](u32 Width, u32 Height) {
        return VkOffset3D{.x = static_cast<i32>(Width), .y = static_cast<i32>(Height), .z = 1};
    };
    const VkImageBlit2 Region{
        .sType = VK_STRUCTURE_TYPE_IMAGE_BLIT_2,
        .srcSubresource = FirstColorLayer,
        .srcOffsets = {{}, MakeCorner(Source->Description.Width, Source->Description.Height)},
        .dstSubresource = FirstColorLayer,
        .dstOffsets = {{}, MakeCorner(State.SwapchainWidth, State.SwapchainHeight)},
    };
    const VkBlitImageInfo2 BlitInfo{
        .sType = VK_STRUCTURE_TYPE_BLIT_IMAGE_INFO_2,
        .srcImage = Source->Image,
        .srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        .dstImage = Destination,
        .dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .regionCount = 1,
        .pRegions = &Region,
        .filter = VK_FILTER_LINEAR,
    };
    vkCmdBlitImage2(Command, &BlitInfo);

    RecordImageBarrier(
        Command,
        Destination,
        FirstColorSubresource,
        BlitTarget,
        MapResourceState(ResourceState::Present, false, false)
    );
    State.AcquiredImageReadyToPresent = true;
}

void CommandList::BeginGpuTimestampScope(std::string_view ScopeName) {
    if (!IsValid()) {
        return;
    }
    DeviceImplState& State = *OwnerDevice->Impl;
    FrameSyncSlot& Frame = State.CurrentFrame();
    if (!State.FrameActive || !State.Properties.SupportsTimestampQueries || Frame.OpenTimestampScope.has_value()) {
        return;
    }
    // A scope takes two queries.
    if (Frame.NextTimestampQuery + 2 > FrameSyncSlot::MaxTimestampQueries) {
        if (!State.ReportedMissingTimestamps) {
            PLANA_LOG_ERROR("GPU pass times are incomplete: '{}' and later passes have no queries left", ScopeName);
            State.ReportedMissingTimestamps = true;
        }
        return;
    }
    const TimestampScopeRecord& Scope = Frame.OpenTimestampScope.emplace(
        TimestampScopeRecord{
            .Name = std::string(ScopeName),
            .StartQuery = Frame.NextTimestampQuery,
            .EndQuery = Frame.NextTimestampQuery + 1u,
        }
    );
    Frame.NextTimestampQuery += 2u;
    if (vkCmdBeginDebugUtilsLabelEXT != nullptr) {
        const VkDebugUtilsLabelEXT LabelInfo{
            .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT,
            .pLabelName = Scope.Name.c_str(),
        };
        vkCmdBeginDebugUtilsLabelEXT(static_cast<VkCommandBuffer>(NativeCommand), &LabelInfo);
    }
    vkCmdWriteTimestamp2(
        static_cast<VkCommandBuffer>(NativeCommand),
        VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,
        Frame.TimestampPool,
        Scope.StartQuery
    );
}

void CommandList::EndGpuTimestampScope() {
    if (!IsValid()) {
        return;
    }
    FrameSyncSlot& Frame = OwnerDevice->Impl->CurrentFrame();
    if (!Frame.OpenTimestampScope.has_value()) {
        return;
    }
    vkCmdWriteTimestamp2(
        static_cast<VkCommandBuffer>(NativeCommand),
        VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT,
        Frame.TimestampPool,
        Frame.OpenTimestampScope->EndQuery
    );
    if (vkCmdEndDebugUtilsLabelEXT != nullptr) {
        vkCmdEndDebugUtilsLabelEXT(static_cast<VkCommandBuffer>(NativeCommand));
    }
    Frame.TimestampScopes.push_back(std::move(*Frame.OpenTimestampScope));
    Frame.OpenTimestampScope.reset();
}

}  // namespace plana::rhi
