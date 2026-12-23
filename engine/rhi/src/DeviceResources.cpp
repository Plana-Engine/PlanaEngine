#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include "DeviceInternal.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"

namespace plana::rhi {

BufferHandle Device::CreateBuffer(const BufferDescription& Description) {
    if (!IsInitialized()) {
        return {};
    }
    VkBufferUsageFlags Usage = ToVkBufferUsage(Description.Usage);
    if (!Impl->Properties.SupportsRayQuery) {
        Usage &= ~static_cast<VkBufferUsageFlags>(VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR);
    }
    return CreateBufferWithUsage(*Impl, Description, Usage);
}

BufferHandle CreateBufferWithUsage(
    DeviceImplState& State,
    const BufferDescription& Description,
    VkBufferUsageFlags Usage
) {
    if (Description.SizeBytes == 0) {
        return {};
    }

    VkBufferCreateInfo BufferInfo{};
    BufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    BufferInfo.size = Description.SizeBytes;
    BufferInfo.usage = Usage;
    if (Description.Memory == MemoryUsage::GpuOnly) {
        BufferInfo.usage |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    }
    BufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VmaAllocationCreateInfo AllocationCreateInfo{};
    switch (Description.Memory) {
        case MemoryUsage::CpuToGpu:
            AllocationCreateInfo.usage = VMA_MEMORY_USAGE_AUTO;
            AllocationCreateInfo.flags =
                VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
            break;
        case MemoryUsage::GpuToCpu:
            AllocationCreateInfo.usage = VMA_MEMORY_USAGE_AUTO;
            AllocationCreateInfo.flags =
                VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
            break;
        case MemoryUsage::GpuOnly:
            AllocationCreateInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
            break;
    }

    VkBuffer NativeBuffer = VK_NULL_HANDLE;
    VmaAllocation Allocation = VK_NULL_HANDLE;
    VmaAllocationInfo AllocationInfo{};
    if (vmaCreateBuffer(
            State.Allocator,
            &BufferInfo,
            &AllocationCreateInfo,
            &NativeBuffer,
            &Allocation,
            &AllocationInfo
        ) != VK_SUCCESS) {
        PLANA_LOG_ERROR("vmaCreateBuffer failed ({} bytes)", Description.SizeBytes);
        return {};
    }

    VkDeviceAddress DeviceAddress = 0;
    if ((Usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) != 0) {
        VkBufferDeviceAddressInfo AddressInfo{};
        AddressInfo.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
        AddressInfo.buffer = NativeBuffer;
        DeviceAddress = vkGetBufferDeviceAddress(State.LogicalDevice, &AddressInfo);
    }

    u32 SlotIndex = 0;
    if (!State.FreeBufferIndices.empty()) {
        SlotIndex = State.FreeBufferIndices.back();
        State.FreeBufferIndices.pop_back();
    } else {
        SlotIndex = static_cast<u32>(State.Buffers.size());
        State.Buffers.emplace_back();
    }

    BufferSlot& Slot = State.Buffers[SlotIndex];
    Slot.Buffer = NativeBuffer;
    Slot.Allocation = Allocation;
    Slot.AllocationInfo = AllocationInfo;
    Slot.Description = Description;
    Slot.DeviceAddress = DeviceAddress;
    Slot.Alive = true;
    return BufferHandle{.Index = SlotIndex, .Generation = Slot.Generation};
}

void Device::DestroyBuffer(BufferHandle Handle) {
    if (!IsInitialized() || !Handle.IsValid() || Handle.Index >= Impl->Buffers.size()) {
        return;
    }
    BufferSlot& Slot = Impl->Buffers[Handle.Index];
    if (!Slot.Alive || Slot.Generation != Handle.Generation) {
        return;
    }

    DeferredDeletionEntry Entry{};
    Entry.RetireTimelineValue = Impl->GetSafeRetireTimelineValue();
    Entry.Kind = DeferredResourceKind::Buffer;
    Entry.Buffer = Slot.Buffer;
    Entry.Allocation = Slot.Allocation;

    Slot.Buffer = VK_NULL_HANDLE;
    Slot.Allocation = VK_NULL_HANDLE;
    Slot.DeviceAddress = 0;
    Slot.Alive = false;
    ++Slot.Generation;
    if (Slot.Generation == 0) {
        Slot.Generation = 1;
    }
    Impl->FreeBufferIndices.push_back(Handle.Index);

    if (GetCompletedTimelineValue() >= Entry.RetireTimelineValue) {
        DestroyDeferredEntryNow(*Impl, Entry);
    } else {
        Impl->PendingDeletions.push_back(std::move(Entry));
    }
}

void* Device::MapBuffer(BufferHandle Handle) {
    if (!IsInitialized() || !Handle.IsValid() || Handle.Index >= Impl->Buffers.size()) {
        return nullptr;
    }
    BufferSlot& Slot = Impl->Buffers[Handle.Index];
    if (!Slot.Alive || Slot.Generation != Handle.Generation) {
        return nullptr;
    }
    if (Slot.AllocationInfo.pMappedData != nullptr) {
        return Slot.AllocationInfo.pMappedData;
    }
    void* Mapped = nullptr;
    if (vmaMapMemory(Impl->Allocator, Slot.Allocation, &Mapped) != VK_SUCCESS) {
        return nullptr;
    }
    return Mapped;
}

void Device::UnmapBuffer(BufferHandle Handle) {
    if (!IsInitialized() || !Handle.IsValid() || Handle.Index >= Impl->Buffers.size()) {
        return;
    }
    BufferSlot& Slot = Impl->Buffers[Handle.Index];
    if (!Slot.Alive || Slot.Generation != Handle.Generation) {
        return;
    }
    if (Slot.Description.Memory == MemoryUsage::CpuToGpu) {
        vmaFlushAllocation(Impl->Allocator, Slot.Allocation, 0, VK_WHOLE_SIZE);
    }
    if (Slot.AllocationInfo.pMappedData == nullptr) {
        vmaUnmapMemory(Impl->Allocator, Slot.Allocation);
    }
}

bool Device::UploadBufferData(
    BufferHandle DestinationBuffer,
    const void* Data,
    usize SizeBytes,
    usize DestinationOffsetBytes
) {
    PLANA_PROFILE_SCOPE("Rhi::UploadBufferData");
    const BufferSlot* DestinationSlot = Impl->FindBuffer(DestinationBuffer);
    if (DestinationSlot == nullptr || Data == nullptr || SizeBytes == 0 ||
        DestinationOffsetBytes + SizeBytes > DestinationSlot->Description.SizeBytes) {
        return false;
    }

    if (DestinationSlot->Description.Memory != MemoryUsage::GpuOnly) {
        void* Ptr = MapBuffer(DestinationBuffer);
        if (Ptr == nullptr) {
            return false;
        }
        std::memcpy(static_cast<u8*>(Ptr) + DestinationOffsetBytes, Data, SizeBytes);
        vmaFlushAllocation(Impl->Allocator, DestinationSlot->Allocation, DestinationOffsetBytes, SizeBytes);
        UnmapBuffer(DestinationBuffer);
        return true;
    }

    // CreateBuffer can grow the buffer table, which would leave DestinationSlot dangling, so read it before.
    const ResourceState PostUploadState = StateAfterUpload(DestinationSlot->Description.Usage);
    const BufferHandle Staging = CreateBuffer(
        BufferDescription{
            .SizeBytes = SizeBytes,
            .Usage = BufferUsage::StagingSource,
            .Memory = MemoryUsage::CpuToGpu,
            .DebugName = "TransientUploadStaging",
        }
    );
    if (!Staging.IsValid()) {
        return false;
    }

    void* StagingPtr = MapBuffer(Staging);
    if (StagingPtr == nullptr) {
        DestroyBuffer(Staging);
        return false;
    }
    std::memcpy(StagingPtr, Data, SizeBytes);
    const BufferSlot* StagingSlot = Impl->FindBuffer(Staging);
    vmaFlushAllocation(Impl->Allocator, StagingSlot->Allocation, 0, SizeBytes);
    UnmapBuffer(Staging);

    const bool Ok = RecordBeforeFrame([&](CommandList& Command) {
        Command.CopyBuffer(Staging, DestinationBuffer, SizeBytes, 0, DestinationOffsetBytes);
        Command.BufferTransition(DestinationBuffer, ResourceState::TransferDestination, PostUploadState);
    });
    DestroyBuffer(Staging);
    LimitPendingStaging(SizeBytes);
    return Ok;
}

bool Device::ReadbackBufferData(BufferHandle SourceBuffer, void* OutData, usize SizeBytes, usize SourceOffsetBytes) {
    const BufferSlot* SourceSlot = Impl->FindBuffer(SourceBuffer);
    if (SourceSlot == nullptr || OutData == nullptr || SizeBytes == 0 ||
        SourceOffsetBytes + SizeBytes > SourceSlot->Description.SizeBytes) {
        return false;
    }

    void* Ptr = MapBuffer(SourceBuffer);
    if (Ptr == nullptr) {
        return false;
    }
    vmaInvalidateAllocation(Impl->Allocator, SourceSlot->Allocation, SourceOffsetBytes, SizeBytes);
    std::memcpy(OutData, static_cast<const u8*>(Ptr) + SourceOffsetBytes, SizeBytes);
    UnmapBuffer(SourceBuffer);
    return true;
}

u64 Device::GetBufferDeviceAddress(BufferHandle Handle) const noexcept {
    const BufferSlot* Slot = Impl->FindBuffer(Handle);
    return Slot != nullptr ? static_cast<u64>(Slot->DeviceAddress) : 0ULL;
}

TextureHandle Device::CreateTexture(const TextureDescription& Description) {
    if (!IsInitialized() || Description.Width == 0 || Description.Height == 0 || Description.Depth == 0) {
        return {};
    }

    const VkFormat NativeFormat = ToVkFormat(Description.PixelFormat);
    if (NativeFormat == VK_FORMAT_UNDEFINED) {
        return {};
    }

    const bool IsCube = (Description.Dimension == TextureDimension::TextureCube);
    const bool Is3D = (Description.Dimension == TextureDimension::Texture3D || Description.Depth > 1);
    const u32 EffectiveLayers = IsCube ? 6u : (Is3D ? 1u : std::max<u32>(1u, Description.ArrayLayers));

    VkImageCreateInfo ImageInfo{
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .flags = IsCube ? static_cast<VkImageCreateFlags>(VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT) : 0u,
        .imageType = Is3D ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D,
        .format = NativeFormat,
        .extent =
            {
                .width = Description.Width,
                .height = Description.Height,
                .depth = Is3D ? Description.Depth : 1u,
            },
        .mipLevels = std::max<u32>(1u, Description.MipLevels),
        .arrayLayers = EffectiveLayers,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = ToVkImageUsage(Description.Usage),
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };

    VmaAllocationCreateInfo AllocationInfo{};
    AllocationInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;

    VkImage Image = VK_NULL_HANDLE;
    VmaAllocation Allocation = VK_NULL_HANDLE;
    if (vmaCreateImage(Impl->Allocator, &ImageInfo, &AllocationInfo, &Image, &Allocation, nullptr) != VK_SUCCESS) {
        PLANA_LOG_ERROR("vmaCreateImage failed ({}x{}x{})", Description.Width, Description.Height, EffectiveLayers);
        return {};
    }

    VkImageAspectFlags Aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    if (HasStencilAspect(Description.PixelFormat)) {
        Aspect = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    } else if (IsDepthFormat(Description.PixelFormat)) {
        Aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
    }

    VkImageViewType ViewType = VK_IMAGE_VIEW_TYPE_2D;
    if (IsCube) {
        ViewType = VK_IMAGE_VIEW_TYPE_CUBE;
    } else if (Is3D) {
        ViewType = VK_IMAGE_VIEW_TYPE_3D;
    } else if (Description.Dimension == TextureDimension::Texture2DArray || EffectiveLayers > 1u) {
        ViewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    }

    VkImageViewCreateInfo ViewInfo{};
    ViewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ViewInfo.image = Image;
    ViewInfo.viewType = ViewType;
    ViewInfo.format = NativeFormat;
    ViewInfo.subresourceRange.aspectMask = Aspect;
    ViewInfo.subresourceRange.baseMipLevel = 0;
    ViewInfo.subresourceRange.levelCount = ImageInfo.mipLevels;
    ViewInfo.subresourceRange.baseArrayLayer = 0;
    ViewInfo.subresourceRange.layerCount = EffectiveLayers;

    VkImageView View = VK_NULL_HANDLE;
    if (vkCreateImageView(Impl->LogicalDevice, &ViewInfo, nullptr, &View) != VK_SUCCESS) {
        vmaDestroyImage(Impl->Allocator, Image, Allocation);
        return {};
    }

    VkImageView DepthOnlySampleView = VK_NULL_HANDLE;
    if (HasStencilAspect(Description.PixelFormat) && HasTextureUsage(Description.Usage, TextureUsage::Sampled)) {
        VkImageViewCreateInfo DepthViewInfo = ViewInfo;
        DepthViewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        if (vkCreateImageView(Impl->LogicalDevice, &DepthViewInfo, nullptr, &DepthOnlySampleView) != VK_SUCCESS) {
            vkDestroyImageView(Impl->LogicalDevice, View, nullptr);
            vmaDestroyImage(Impl->Allocator, Image, Allocation);
            return {};
        }
    }

    u32 SlotIndex = 0;
    if (!Impl->FreeTextureIndices.empty()) {
        SlotIndex = Impl->FreeTextureIndices.back();
        Impl->FreeTextureIndices.pop_back();
    } else {
        SlotIndex = static_cast<u32>(Impl->Textures.size());
        Impl->Textures.emplace_back();
    }

    TextureSlot& Slot = Impl->Textures[SlotIndex];
    Slot.Image = Image;
    Slot.View = View;
    Slot.DepthOnlySampleView = DepthOnlySampleView;
    Slot.SubViews.clear();
    Slot.Allocation = Allocation;
    Slot.Description = Description;
    Slot.Description.MipLevels = ImageInfo.mipLevels;
    Slot.Description.ArrayLayers = EffectiveLayers;
    if (Is3D) {
        Slot.Description.Dimension = TextureDimension::Texture3D;
    }
    Slot.NativeFormat = NativeFormat;
    Slot.AspectMask = Aspect;
    Slot.Alive = true;
    return TextureHandle{.Index = SlotIndex, .Generation = Slot.Generation};
}

void Device::DestroyTexture(TextureHandle Handle) {
    if (!IsInitialized() || !Handle.IsValid() || Handle.Index >= Impl->Textures.size()) {
        return;
    }
    TextureSlot& Slot = Impl->Textures[Handle.Index];
    if (!Slot.Alive || Slot.Generation != Handle.Generation) {
        return;
    }

    DeferredDeletionEntry Entry{};
    Entry.RetireTimelineValue = Impl->GetSafeRetireTimelineValue();
    Entry.Kind = DeferredResourceKind::Texture;
    Entry.Image = Slot.Image;
    Entry.MainView = Slot.View;
    Entry.Allocation = Slot.Allocation;
    Entry.ExtraViews.reserve(Slot.SubViews.size());
    for (const SubresourceImageView& Sub : Slot.SubViews) {
        if (Sub.View != VK_NULL_HANDLE) {
            Entry.ExtraViews.push_back(Sub.View);
        }
    }

    if (Slot.DepthOnlySampleView != VK_NULL_HANDLE) {
        Entry.ExtraViews.push_back(Slot.DepthOnlySampleView);
    }

    Slot.SubViews.clear();
    Slot.View = VK_NULL_HANDLE;
    Slot.DepthOnlySampleView = VK_NULL_HANDLE;
    Slot.Image = VK_NULL_HANDLE;
    Slot.Allocation = VK_NULL_HANDLE;
    Slot.Alive = false;
    ++Slot.Generation;
    if (Slot.Generation == 0) {
        Slot.Generation = 1;
    }
    Impl->FreeTextureIndices.push_back(Handle.Index);

    if (GetCompletedTimelineValue() >= Entry.RetireTimelineValue) {
        DestroyDeferredEntryNow(*Impl, Entry);
    } else {
        Impl->PendingDeletions.push_back(std::move(Entry));
    }
}

bool Device::UploadTextureData(
    TextureHandle DestinationTexture,
    const void* Pixels,
    usize SizeBytes,
    ResourceState FinalState
) {
    const std::array<TextureUploadSlice, 1> Slices = {{
        {.MipLevel = 0, .ArrayLayer = 0, .Pixels = Pixels, .SizeBytes = SizeBytes},
    }};
    return UploadTextureSubresources(DestinationTexture, Slices, FinalState);
}

bool Device::UploadTextureSubresources(
    TextureHandle DestinationTexture,
    std::span<const TextureUploadSlice> Slices,
    ResourceState FinalState
) {
    PLANA_PROFILE_SCOPE("Rhi::UploadTextureSubresources");
    const TextureSlot* DestinationSlot = Impl->FindTexture(DestinationTexture);
    if (DestinationSlot == nullptr || Slices.empty()) {
        return false;
    }

    const Format PixelFormat = DestinationSlot->Description.PixelFormat;
    if (GetFormatBlock(PixelFormat).BytesPerBlock == 0) {
        return false;
    }
    constexpr u64 SliceAlignment = 48ULL;
    const auto AlignSliceOffset = [](u64 Offset) noexcept -> u64 {
        const u64 Remainder = Offset % SliceAlignment;
        return Remainder == 0ULL ? Offset : (Offset + (SliceAlignment - Remainder));
    };

    u64 TotalBytes = 0;
    for (const TextureUploadSlice& Slice : Slices) {
        if (Slice.Pixels == nullptr || Slice.SizeBytes == 0 ||
            Slice.MipLevel >= DestinationSlot->Description.MipLevels || Slice.MipLevel >= 32u ||
            Slice.ArrayLayer >= DestinationSlot->Description.ArrayLayers) {
            return false;
        }
        const u32 MipW = std::max(1u, DestinationSlot->Description.Width >> Slice.MipLevel);
        const u32 MipH = std::max(1u, DestinationSlot->Description.Height >> Slice.MipLevel);
        const u32 MipD = (DestinationSlot->Description.Dimension == TextureDimension::Texture3D)
            ? std::max(1u, DestinationSlot->Description.Depth >> Slice.MipLevel)
            : 1u;
        const u64 ExpectedBytes = GetFormatRegionBytes(PixelFormat, MipW, MipH, MipD);
        if (Slice.SizeBytes < ExpectedBytes) {
            return false;
        }
        TotalBytes = AlignSliceOffset(TotalBytes);
        TotalBytes += Slice.SizeBytes;
    }

    const BufferHandle Staging = CreateBuffer(
        BufferDescription{
            .SizeBytes = TotalBytes,
            .Usage = BufferUsage::StagingSource,
            .Memory = MemoryUsage::CpuToGpu,
            .DebugName = "TransientTextureSubresourceStaging",
        }
    );
    if (!Staging.IsValid()) {
        return false;
    }

    void* MappedPtr = MapBuffer(Staging);
    if (MappedPtr == nullptr) {
        DestroyBuffer(Staging);
        return false;
    }

    std::vector<u64> Offsets;
    Offsets.reserve(Slices.size());
    u64 RunningOffset = 0;
    for (const TextureUploadSlice& Slice : Slices) {
        RunningOffset = AlignSliceOffset(RunningOffset);
        Offsets.push_back(RunningOffset);
        std::memcpy(static_cast<u8*>(MappedPtr) + RunningOffset, Slice.Pixels, Slice.SizeBytes);
        RunningOffset += Slice.SizeBytes;
    }

    const BufferSlot* StagingSlot = Impl->FindBuffer(Staging);
    vmaFlushAllocation(Impl->Allocator, StagingSlot->Allocation, 0, TotalBytes);
    UnmapBuffer(Staging);

    const bool Ok = RecordBeforeFrame([&](CommandList& Command) {
        Command.TextureTransition(DestinationTexture, ResourceState::Undefined, ResourceState::TransferDestination);
        for (usize Index = 0; Index < Slices.size(); ++Index) {
            Command.CopyBufferToTextureSubresource(
                Staging,
                Offsets[Index],
                DestinationTexture,
                Slices[Index].MipLevel,
                Slices[Index].ArrayLayer
            );
        }
        Command.TextureTransition(DestinationTexture, ResourceState::TransferDestination, FinalState);
    });

    DestroyBuffer(Staging);
    LimitPendingStaging(TotalBytes);
    return Ok;
}

void Device::LimitPendingStaging(u64 AddedBytes) {
    // Several frames of streaming uploads (GpuAssetCache's budget is 16 MB a frame) stay below this; only loading a
    // whole scene reaches it.
    constexpr u64 MaxPendingStagingBytes = 64ULL * 1024ULL * 1024ULL;
    Impl->OpenPreFrameStagingBytes += AddedBytes;
    if (Impl->OpenPreFrameStagingBytes > MaxPendingStagingBytes && !Impl->FrameActive) {
        WaitIdle();
    }
}

TextureDescription Device::GetTextureDescription(TextureHandle Handle) const {
    const TextureSlot* Slot = Impl->FindTexture(Handle);
    return Slot != nullptr ? Slot->Description : TextureDescription{};
}

SamplerHandle Device::CreateSampler(const SamplerDescription& Description) {
    if (!IsInitialized()) {
        return {};
    }

    VkSamplerCreateInfo SamplerInfo{};
    SamplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    SamplerInfo.magFilter = Description.LinearFilter ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    SamplerInfo.minFilter = Description.LinearFilter ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    SamplerInfo.mipmapMode =
        Description.LinearMipFilter ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;

    VkSamplerAddressMode AddressMode = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    if (Description.AddressBorderWhite) {
        AddressMode = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
        SamplerInfo.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
    } else if (Description.AddressClamp) {
        AddressMode = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    }
    SamplerInfo.addressModeU = AddressMode;
    SamplerInfo.addressModeV = AddressMode;
    SamplerInfo.addressModeW = AddressMode;
    SamplerInfo.minLod = Description.MinLod;
    SamplerInfo.maxLod = Description.MaxLod;

    if (Description.MaxAnisotropy > 1.0f && Impl->Properties.SupportsSamplerAnisotropy) {
        SamplerInfo.anisotropyEnable = VK_TRUE;
        SamplerInfo.maxAnisotropy = std::min(Description.MaxAnisotropy, Impl->Properties.MaxSamplerAnisotropy);
    }

    if (Description.CompareEnable) {
        SamplerInfo.compareEnable = VK_TRUE;
        SamplerInfo.compareOp = ToVkCompareOp(Description.Compare);
    }

    VkSampler Sampler = VK_NULL_HANDLE;
    if (vkCreateSampler(Impl->LogicalDevice, &SamplerInfo, nullptr, &Sampler) != VK_SUCCESS) {
        return {};
    }

    u32 SlotIndex = 0;
    if (!Impl->FreeSamplerIndices.empty()) {
        SlotIndex = Impl->FreeSamplerIndices.back();
        Impl->FreeSamplerIndices.pop_back();
    } else {
        SlotIndex = static_cast<u32>(Impl->Samplers.size());
        Impl->Samplers.emplace_back();
    }

    SamplerSlot& Slot = Impl->Samplers[SlotIndex];
    Slot.Sampler = Sampler;
    Slot.Description = Description;
    Slot.Alive = true;
    return SamplerHandle{.Index = SlotIndex, .Generation = Slot.Generation};
}

void Device::DestroySampler(SamplerHandle Handle) {
    if (!IsInitialized() || !Handle.IsValid() || Handle.Index >= Impl->Samplers.size()) {
        return;
    }
    SamplerSlot& Slot = Impl->Samplers[Handle.Index];
    if (!Slot.Alive || Slot.Generation != Handle.Generation) {
        return;
    }

    DeferredDeletionEntry Entry{};
    Entry.RetireTimelineValue = Impl->GetSafeRetireTimelineValue();
    Entry.Kind = DeferredResourceKind::Sampler;
    Entry.Sampler = Slot.Sampler;

    Slot.Sampler = VK_NULL_HANDLE;
    Slot.Alive = false;
    ++Slot.Generation;
    if (Slot.Generation == 0) {
        Slot.Generation = 1;
    }
    Impl->FreeSamplerIndices.push_back(Handle.Index);

    if (GetCompletedTimelineValue() >= Entry.RetireTimelineValue) {
        DestroyDeferredEntryNow(*Impl, Entry);
    } else {
        Impl->PendingDeletions.push_back(std::move(Entry));
    }
}

ShaderHandle Device::CreateShader(
    std::span<const u32> SpirvWords,
    ShaderStage Stage,
    std::string_view EntryPoint,
    std::string_view DebugName
) {
    if (!IsInitialized() || SpirvWords.empty()) {
        return {};
    }

    VkShaderModuleCreateInfo ModuleInfo{};
    ModuleInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    ModuleInfo.codeSize = SpirvWords.size() * sizeof(u32);
    ModuleInfo.pCode = SpirvWords.data();

    VkShaderModule Module = VK_NULL_HANDLE;
    if (vkCreateShaderModule(Impl->LogicalDevice, &ModuleInfo, nullptr, &Module) != VK_SUCCESS) {
        PLANA_LOG_ERROR("vkCreateShaderModule failed for '{}'", DebugName);
        return {};
    }

    u32 SlotIndex = 0;
    if (!Impl->FreeShaderIndices.empty()) {
        SlotIndex = Impl->FreeShaderIndices.back();
        Impl->FreeShaderIndices.pop_back();
    } else {
        SlotIndex = static_cast<u32>(Impl->Shaders.size());
        Impl->Shaders.emplace_back();
    }

    ShaderSlot& Slot = Impl->Shaders[SlotIndex];
    Slot.Module = Module;
    Slot.Stage = Stage;
    Slot.EntryPoint = EntryPoint.empty() ? "main" : std::string(EntryPoint);
    Slot.DebugName = std::string(DebugName);
    Slot.Alive = true;
    return ShaderHandle{.Index = SlotIndex, .Generation = Slot.Generation};
}

void Device::DestroyShader(ShaderHandle Handle) {
    if (!IsInitialized() || !Handle.IsValid() || Handle.Index >= Impl->Shaders.size()) {
        return;
    }
    ShaderSlot& Slot = Impl->Shaders[Handle.Index];
    if (!Slot.Alive || Slot.Generation != Handle.Generation) {
        return;
    }

    DeferredDeletionEntry Entry{};
    Entry.RetireTimelineValue = Impl->GetSafeRetireTimelineValue();
    Entry.Kind = DeferredResourceKind::Shader;
    Entry.ShaderModule = Slot.Module;

    Slot.Module = VK_NULL_HANDLE;
    Slot.Alive = false;
    ++Slot.Generation;
    if (Slot.Generation == 0) {
        Slot.Generation = 1;
    }
    Impl->FreeShaderIndices.push_back(Handle.Index);

    if (GetCompletedTimelineValue() >= Entry.RetireTimelineValue) {
        DestroyDeferredEntryNow(*Impl, Entry);
    } else {
        Impl->PendingDeletions.push_back(std::move(Entry));
    }
}

}  // namespace plana::rhi
