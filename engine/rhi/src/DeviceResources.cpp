#include <algorithm>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "DeviceInternal.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"

namespace plana::rhi {

namespace {

[[nodiscard]] VmaAllocationCreateInfo MakeAllocationInfo(MemoryUsage Memory) noexcept {
    switch (Memory) {
        case MemoryUsage::CpuToGpu:
            return VmaAllocationCreateInfo{
                .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT,
                .usage = VMA_MEMORY_USAGE_AUTO,
            };
        case MemoryUsage::GpuToCpu:
            return VmaAllocationCreateInfo{
                .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT,
                .usage = VMA_MEMORY_USAGE_AUTO,
            };
        case MemoryUsage::GpuOnly:
            return VmaAllocationCreateInfo{.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    }
    std::unreachable();
}

// The description with every count the image really has: a cube has 6 layers and a 3D texture has one.
[[nodiscard]] TextureDescription MakeExactDescription(const TextureDescription& Description) {
    TextureDescription Exact = Description;
    Exact.MipLevels = std::max(1u, Description.MipLevels);
    Exact.ArrayLayers = std::max(1u, Description.ArrayLayers);
    if (Description.Dimension == TextureDimension::TextureCube) {
        Exact.ArrayLayers = 6;
    } else if (Description.Dimension == TextureDimension::Texture3D || Description.Depth > 1) {
        Exact.Dimension = TextureDimension::Texture3D;
        Exact.ArrayLayers = 1;
    }
    return Exact;
}

[[nodiscard]] VkImageCreateInfo MakeImageInfo(const TextureDescription& Description) noexcept {
    const bool IsCube = Description.Dimension == TextureDimension::TextureCube;
    const bool Is3D = Description.Dimension == TextureDimension::Texture3D;
    return VkImageCreateInfo{
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .flags = IsCube ? static_cast<VkImageCreateFlags>(VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT) : 0u,
        .imageType = Is3D ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D,
        .format = ToVkFormat(Description.PixelFormat),
        .extent = GetMipExtent(Description, 0),
        .mipLevels = Description.MipLevels,
        .arrayLayers = Description.ArrayLayers,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = ToVkImageUsage(Description.Usage),
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
}

[[nodiscard]] VkImageAspectFlags GetAspectMask(Format PixelFormat) noexcept {
    if (HasStencilAspect(PixelFormat)) {
        return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    }
    return IsDepthFormat(PixelFormat) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
}

[[nodiscard]] VkImageViewType GetViewType(const TextureDescription& Description) noexcept {
    switch (Description.Dimension) {
        case TextureDimension::TextureCube:
            return VK_IMAGE_VIEW_TYPE_CUBE;
        case TextureDimension::Texture3D:
            return VK_IMAGE_VIEW_TYPE_3D;
        case TextureDimension::Texture2DArray:
            return VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        case TextureDimension::Texture2D:
            return Description.ArrayLayers > 1u ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    }
    std::unreachable();
}

// A view of the whole texture. Null when Vulkan refuses it.
[[nodiscard]] VkImageView CreateWholeView(
    const DeviceImplState& State,
    const TextureObject& Texture,
    VkImageAspectFlags AspectMask
) {
    const VkImageViewCreateInfo ViewInfo{
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = Texture.Image,
        .viewType = GetViewType(Texture.Description),
        .format = Texture.NativeFormat,
        .subresourceRange = {
            .aspectMask = AspectMask,
            .baseMipLevel = 0,
            .levelCount = Texture.Description.MipLevels,
            .baseArrayLayer = 0,
            .layerCount = Texture.Description.ArrayLayers,
        },
    };
    VkImageView View = VK_NULL_HANDLE;
    return vkCreateImageView(State.LogicalDevice, &ViewInfo, nullptr, &View) == VK_SUCCESS ? View : VK_NULL_HANDLE;
}

[[nodiscard]] bool FitsTexture(const TextureUploadSlice& Slice, const TextureDescription& Description) {
    if (Slice.Pixels == nullptr || Slice.MipLevel >= Description.MipLevels ||
        Slice.ArrayLayer >= Description.ArrayLayers) {
        return false;
    }
    const VkExtent3D Extent = GetMipExtent(Description, Slice.MipLevel);
    const u64 RegionBytes = GetFormatRegionBytes(Description.PixelFormat, Extent.width, Extent.height, Extent.depth);
    return RegionBytes > 0 && Slice.SizeBytes >= RegionBytes;
}

}  // namespace

VkExtent3D GetMipExtent(const TextureDescription& Description, u32 MipLevel) noexcept {
    const bool Is3D = Description.Dimension == TextureDimension::Texture3D;
    return VkExtent3D{
        .width = std::max(1u, Description.Width >> MipLevel),
        .height = std::max(1u, Description.Height >> MipLevel),
        .depth = Is3D ? std::max(1u, Description.Depth >> MipLevel) : 1u,
    };
}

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

    const VkBufferUsageFlags UploadUsage =
        Description.Memory == MemoryUsage::GpuOnly ? VkBufferUsageFlags{VK_BUFFER_USAGE_TRANSFER_DST_BIT} : 0u;
    const VkBufferCreateInfo BufferInfo{
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = Description.SizeBytes,
        .usage = Usage | UploadUsage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    const VmaAllocationCreateInfo AllocationCreateInfo = MakeAllocationInfo(Description.Memory);

    BufferObject Buffer{.Description = Description};
    VmaAllocationInfo AllocationInfo{};
    const VkResult Created = vmaCreateBuffer(
        State.Allocator,
        &BufferInfo,
        &AllocationCreateInfo,
        &Buffer.Buffer,
        &Buffer.Allocation,
        &AllocationInfo
    );
    if (Created != VK_SUCCESS) {
        PLANA_LOG_ERROR(
            "vmaCreateBuffer failed for '{}' ({} bytes): VkResult {}",
            Description.DebugName,
            Description.SizeBytes,
            static_cast<i32>(Created)
        );
        return {};
    }
    Buffer.MappedData = AllocationInfo.pMappedData;
    SetDebugName(State, VK_OBJECT_TYPE_BUFFER, Buffer.Buffer, Description.DebugName);

    if ((Usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) != 0) {
        const VkBufferDeviceAddressInfo AddressInfo{
            .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO,
            .buffer = Buffer.Buffer,
        };
        Buffer.DeviceAddress = vkGetBufferDeviceAddress(State.LogicalDevice, &AddressInfo);
    }
    return State.Buffers.Add(std::move(Buffer));
}

void Device::DestroyBuffer(BufferHandle Handle) {
    if (std::optional<BufferObject> Buffer = Impl->Buffers.Take(Handle)) {
        Retire(*Impl, std::move(*Buffer));
    }
}

void* Device::MapBuffer(BufferHandle Handle) {
    const BufferObject* Buffer = Impl->Buffers.Find(Handle);
    return Buffer != nullptr ? Buffer->MappedData : nullptr;
}

void Device::UnmapBuffer(BufferHandle Handle) {
    const BufferObject* Buffer = Impl->Buffers.Find(Handle);
    if (Buffer != nullptr && Buffer->Description.Memory == MemoryUsage::CpuToGpu) {
        vmaFlushAllocation(Impl->Allocator, Buffer->Allocation, 0, VK_WHOLE_SIZE);
    }
}

bool Device::UploadBufferBeforeFrame(
    BufferHandle DestinationBuffer,
    const void* Data,
    usize SizeBytes,
    usize DestinationOffsetBytes
) {
    PLANA_PROFILE_SCOPE("Rhi::UploadBufferBeforeFrame");
    const BufferObject* Destination = Impl->Buffers.Find(DestinationBuffer);
    if (Destination == nullptr || Data == nullptr || SizeBytes == 0 ||
        DestinationOffsetBytes + SizeBytes > Destination->Description.SizeBytes) {
        return false;
    }

    if (Destination->Description.Memory != MemoryUsage::GpuOnly) {
        std::memcpy(static_cast<u8*>(Destination->MappedData) + DestinationOffsetBytes, Data, SizeBytes);
        vmaFlushAllocation(Impl->Allocator, Destination->Allocation, DestinationOffsetBytes, SizeBytes);
        return true;
    }

    // CreateBuffer can grow the buffer table, which would leave Destination dangling, so read it before.
    const ResourceState PostUploadState = StateAfterUpload(Destination->Description.Usage);
    const BufferHandle Staging = CreateBuffer(
        BufferDescription{
            .SizeBytes = SizeBytes,
            .Usage = BufferUsage::TransferSource,
            .Memory = MemoryUsage::CpuToGpu,
            .DebugName = "TransientUploadStaging",
        }
    );
    const bool Uploaded =
        UploadBufferBeforeFrame(Staging, Data, SizeBytes) && RecordBeforeFrame([&](CommandList& Command) {
            ++Impl->UploadCount;
            Command.CopyBuffer(Staging, DestinationBuffer, SizeBytes, 0, DestinationOffsetBytes);
            Command.BufferTransition(DestinationBuffer, ResourceState::TransferDestination, PostUploadState);
        });
    DestroyBuffer(Staging);
    AddStagingBytesAndWaitIfOverLimit(SizeBytes);
    return Uploaded;
}

bool Device::ReadMappedBuffer(BufferHandle SourceBuffer, void* OutData, usize SizeBytes, usize SourceOffsetBytes) {
    const BufferObject* Source = Impl->Buffers.Find(SourceBuffer);
    if (Source == nullptr || Source->MappedData == nullptr || OutData == nullptr || SizeBytes == 0 ||
        SourceOffsetBytes + SizeBytes > Source->Description.SizeBytes) {
        return false;
    }
    vmaInvalidateAllocation(Impl->Allocator, Source->Allocation, SourceOffsetBytes, SizeBytes);
    std::memcpy(OutData, static_cast<const u8*>(Source->MappedData) + SourceOffsetBytes, SizeBytes);
    return true;
}

u64 Device::GetBufferDeviceAddress(BufferHandle Handle) const noexcept {
    const BufferObject* Buffer = Impl->Buffers.Find(Handle);
    return Buffer != nullptr ? Buffer->DeviceAddress : 0ULL;
}

TextureHandle Device::CreateTexture(const TextureDescription& Description) {
    const VkFormat NativeFormat = ToVkFormat(Description.PixelFormat);
    if (!IsInitialized() || Description.Width == 0 || Description.Height == 0 || Description.Depth == 0 ||
        NativeFormat == VK_FORMAT_UNDEFINED) {
        return {};
    }

    TextureObject Texture{
        .Description = MakeExactDescription(Description),
        .NativeFormat = NativeFormat,
        .AspectMask = GetAspectMask(Description.PixelFormat),
    };
    const VkImageCreateInfo ImageInfo = MakeImageInfo(Texture.Description);
    const VmaAllocationCreateInfo AllocationInfo = MakeAllocationInfo(MemoryUsage::GpuOnly);
    const VkResult Created =
        vmaCreateImage(Impl->Allocator, &ImageInfo, &AllocationInfo, &Texture.Image, &Texture.Allocation, nullptr);
    if (Created != VK_SUCCESS) {
        PLANA_LOG_ERROR(
            "vmaCreateImage failed for '{}' ({}x{}x{}): VkResult {}",
            Description.DebugName,
            Description.Width,
            Description.Height,
            Texture.Description.ArrayLayers,
            static_cast<i32>(Created)
        );
        return {};
    }

    Texture.View = CreateWholeView(*Impl, Texture, Texture.AspectMask);
    bool ViewsCreated = Texture.View != VK_NULL_HANDLE;
    if (HasStencilAspect(Description.PixelFormat) && HasTextureUsage(Description.Usage, TextureUsage::Sampled)) {
        Texture.DepthOnlySampleView = CreateWholeView(*Impl, Texture, VK_IMAGE_ASPECT_DEPTH_BIT);
        ViewsCreated = ViewsCreated && Texture.DepthOnlySampleView != VK_NULL_HANDLE;
    }
    if (!ViewsCreated) {
        PLANA_LOG_ERROR("vkCreateImageView failed for '{}'", Description.DebugName);
        DestroyObject(*Impl, std::move(Texture));
        return {};
    }
    SetDebugName(*Impl, VK_OBJECT_TYPE_IMAGE, Texture.Image, Description.DebugName);
    SetDebugName(*Impl, VK_OBJECT_TYPE_IMAGE_VIEW, Texture.View, Description.DebugName);
    return Impl->Textures.Add(std::move(Texture));
}

void Device::DestroyTexture(TextureHandle Handle) {
    if (std::optional<TextureObject> Texture = Impl->Textures.Take(Handle)) {
        Retire(*Impl, std::move(*Texture));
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
    const TextureObject* Destination = Impl->Textures.Find(DestinationTexture);
    if (Destination == nullptr || Slices.empty() || !std::ranges::all_of(Slices, [&](const TextureUploadSlice& Slice) {
            return FitsTexture(Slice, Destination->Description);
        })) {
        return false;
    }

    // Vulkan wants copy offsets on a whole texel block and on 4 bytes; 48 is a multiple of every block size.
    constexpr u64 OffsetAlignment = 48ULL;
    std::vector<u64> Offsets;
    u64 TotalBytes = 0;
    for (const TextureUploadSlice& Slice : Slices) {
        const u64 Offset = AlignUp(TotalBytes, OffsetAlignment);
        Offsets.push_back(Offset);
        TotalBytes = Offset + Slice.SizeBytes;
    }

    const BufferHandle Staging = CreateBuffer(
        BufferDescription{
            .SizeBytes = TotalBytes,
            .Usage = BufferUsage::TransferSource,
            .Memory = MemoryUsage::CpuToGpu,
            .DebugName = "TransientTextureSubresourceStaging",
        }
    );
    bool Uploaded = Staging.IsValid();
    for (usize Index = 0; Uploaded && Index < Slices.size(); ++Index) {
        Uploaded = UploadBufferBeforeFrame(Staging, Slices[Index].Pixels, Slices[Index].SizeBytes, Offsets[Index]);
    }
    if (Uploaded) {
        Uploaded = RecordBeforeFrame([&](CommandList& Command) {
            ++Impl->UploadCount;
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
    }
    DestroyBuffer(Staging);
    AddStagingBytesAndWaitIfOverLimit(TotalBytes);
    return Uploaded;
}

void Device::AddStagingBytesAndWaitIfOverLimit(u64 AddedBytes) {
    // Several frames of streaming uploads (GpuAssetCache's budget is 16 MB a frame) stay below this; only loading a
    // whole scene reaches it.
    constexpr u64 MaxPendingStagingBytes = 64ULL * 1024ULL * 1024ULL;
    Impl->OpenPreFrameStagingBytes += AddedBytes;
    if (Impl->OpenPreFrameStagingBytes > MaxPendingStagingBytes && !Impl->FrameActive) {
        WaitIdle();
    }
}

TextureDescription Device::GetTextureDescription(TextureHandle Handle) const {
    const TextureObject* Texture = Impl->Textures.Find(Handle);
    return Texture != nullptr ? Texture->Description : TextureDescription{};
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
    if (const VkResult Created = vkCreateSampler(Impl->LogicalDevice, &SamplerInfo, nullptr, &Sampler);
        Created != VK_SUCCESS) {
        PLANA_LOG_ERROR(
            "vkCreateSampler failed for '{}': VkResult {}",
            Description.DebugName,
            static_cast<i32>(Created)
        );
        return {};
    }

    SetDebugName(*Impl, VK_OBJECT_TYPE_SAMPLER, Sampler, Description.DebugName);
    return Impl->Samplers.Add(SamplerObject{.Sampler = Sampler, .Description = Description});
}

void Device::DestroySampler(SamplerHandle Handle) {
    if (std::optional<SamplerObject> Sampler = Impl->Samplers.Take(Handle)) {
        Retire(*Impl, *Sampler);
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

    SetDebugName(*Impl, VK_OBJECT_TYPE_SHADER_MODULE, Module, std::string(DebugName));
    return Impl->Shaders.Add(
        ShaderObject{
            .Module = Module,
            .Stage = Stage,
            .EntryPoint = EntryPoint.empty() ? "main" : std::string(EntryPoint),
        }
    );
}

void Device::DestroyShader(ShaderHandle Handle) {
    if (std::optional<ShaderObject> Shader = Impl->Shaders.Take(Handle)) {
        Retire(*Impl, std::move(*Shader));
    }
}

}  // namespace plana::rhi
