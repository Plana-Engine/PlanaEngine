// Translation from rhi enums and flags to Vulkan ones (formats, resource states, depth/stencil, raster, usage).

#include "DeviceInternal.h"

namespace plana::rhi {

VkFormat ToVkFormat(Format PixelFormat) noexcept {
    switch (PixelFormat) {
        case Format::R8Unorm:
            return VK_FORMAT_R8_UNORM;
        case Format::RG8Unorm:
            return VK_FORMAT_R8G8_UNORM;
        case Format::RGBA8Unorm:
            return VK_FORMAT_R8G8B8A8_UNORM;
        case Format::RGBA8Srgb:
            return VK_FORMAT_R8G8B8A8_SRGB;
        case Format::BGRA8Unorm:
            return VK_FORMAT_B8G8R8A8_UNORM;
        case Format::BGRA8Srgb:
            return VK_FORMAT_B8G8R8A8_SRGB;
        case Format::R16Float:
            return VK_FORMAT_R16_SFLOAT;
        case Format::RG16Float:
            return VK_FORMAT_R16G16_SFLOAT;
        case Format::RGBA16Float:
            return VK_FORMAT_R16G16B16A16_SFLOAT;
        case Format::R32Float:
            return VK_FORMAT_R32_SFLOAT;
        case Format::RG32Float:
            return VK_FORMAT_R32G32_SFLOAT;
        case Format::RGB32Float:
            return VK_FORMAT_R32G32B32_SFLOAT;
        case Format::RGBA32Float:
            return VK_FORMAT_R32G32B32A32_SFLOAT;
        case Format::D32Float:
            return VK_FORMAT_D32_SFLOAT;
        case Format::D32FloatS8Uint:
            return VK_FORMAT_D32_SFLOAT_S8_UINT;
        case Format::BC5Unorm:
            return VK_FORMAT_BC5_UNORM_BLOCK;
        case Format::BC7Unorm:
            return VK_FORMAT_BC7_UNORM_BLOCK;
        case Format::BC7Srgb:
            return VK_FORMAT_BC7_SRGB_BLOCK;
        case Format::Undefined:
            break;
    }
    return VK_FORMAT_UNDEFINED;
}

Format FromVkFormat(VkFormat PixelFormat) noexcept {
    switch (PixelFormat) {
        case VK_FORMAT_R8_UNORM:
            return Format::R8Unorm;
        case VK_FORMAT_R8G8_UNORM:
            return Format::RG8Unorm;
        case VK_FORMAT_R8G8B8A8_UNORM:
            return Format::RGBA8Unorm;
        case VK_FORMAT_R8G8B8A8_SRGB:
            return Format::RGBA8Srgb;
        case VK_FORMAT_B8G8R8A8_UNORM:
            return Format::BGRA8Unorm;
        case VK_FORMAT_B8G8R8A8_SRGB:
            return Format::BGRA8Srgb;
        case VK_FORMAT_R16_SFLOAT:
            return Format::R16Float;
        case VK_FORMAT_R16G16_SFLOAT:
            return Format::RG16Float;
        case VK_FORMAT_R16G16B16A16_SFLOAT:
            return Format::RGBA16Float;
        case VK_FORMAT_R32_SFLOAT:
            return Format::R32Float;
        case VK_FORMAT_R32G32_SFLOAT:
            return Format::RG32Float;
        case VK_FORMAT_R32G32B32_SFLOAT:
            return Format::RGB32Float;
        case VK_FORMAT_R32G32B32A32_SFLOAT:
            return Format::RGBA32Float;
        case VK_FORMAT_D32_SFLOAT:
            return Format::D32Float;
        case VK_FORMAT_D32_SFLOAT_S8_UINT:
            return Format::D32FloatS8Uint;
        case VK_FORMAT_BC5_UNORM_BLOCK:
            return Format::BC5Unorm;
        case VK_FORMAT_BC7_UNORM_BLOCK:
            return Format::BC7Unorm;
        case VK_FORMAT_BC7_SRGB_BLOCK:
            return Format::BC7Srgb;
        default:
            return Format::Undefined;
    }
}

SyncAccessInfo MapResourceState(ResourceState State, bool IsDepth, bool IsSourceBarrier) noexcept {
    switch (State) {
        case ResourceState::Undefined:
            return SyncAccessInfo{
                .StageMask =
                    IsSourceBarrier ? VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                .AccessMask = VK_ACCESS_2_NONE,
                .ImageLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            };
        case ResourceState::TransferSource:
            return SyncAccessInfo{
                .StageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                .AccessMask = VK_ACCESS_2_TRANSFER_READ_BIT,
                .ImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            };
        case ResourceState::TransferDestination:
            return SyncAccessInfo{
                .StageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                .AccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
                .ImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            };
        case ResourceState::VertexAndIndexBuffer:
            return SyncAccessInfo{
                .StageMask = VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT,
                .AccessMask = VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_2_INDEX_READ_BIT,
                .ImageLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            };
        case ResourceState::ShaderRead:
            return SyncAccessInfo{
                .StageMask = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                    VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                .AccessMask = VK_ACCESS_2_SHADER_READ_BIT,
                .ImageLayout =
                    IsDepth ? VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            };
        case ResourceState::StorageReadWrite:
            return SyncAccessInfo{
                .StageMask = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                    VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                .AccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                .ImageLayout = VK_IMAGE_LAYOUT_GENERAL,
            };
        case ResourceState::ColorAttachment:
            return SyncAccessInfo{
                .StageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                .AccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                .ImageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            };
        case ResourceState::DepthAttachmentWrite:
            return SyncAccessInfo{
                .StageMask = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                .AccessMask =
                    VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                .ImageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
            };
        case ResourceState::DepthAttachmentRead:
            return SyncAccessInfo{
                .StageMask = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                .AccessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT,
                .ImageLayout = VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL,
            };
        case ResourceState::Present:
            return SyncAccessInfo{
                .StageMask = IsSourceBarrier ? VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT : VK_PIPELINE_STAGE_2_NONE,
                .AccessMask = VK_ACCESS_2_NONE,
                .ImageLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
            };
        case ResourceState::IndirectArgument:
            return SyncAccessInfo{
                .StageMask = VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT,
                .AccessMask = VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT,
                .ImageLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            };
    }
    return SyncAccessInfo{};
}

VkCompareOp ToVkCompareOp(CompareOp Op) noexcept {
    switch (Op) {
        case CompareOp::Never:
            return VK_COMPARE_OP_NEVER;
        case CompareOp::Less:
            return VK_COMPARE_OP_LESS;
        case CompareOp::LessOrEqual:
            return VK_COMPARE_OP_LESS_OR_EQUAL;
        case CompareOp::Equal:
            return VK_COMPARE_OP_EQUAL;
        case CompareOp::Greater:
            return VK_COMPARE_OP_GREATER;
        case CompareOp::GreaterOrEqual:
            return VK_COMPARE_OP_GREATER_OR_EQUAL;
        case CompareOp::Always:
            break;
    }
    return VK_COMPARE_OP_ALWAYS;
}

VkStencilOp ToVkStencilOp(StencilOp Op) noexcept {
    switch (Op) {
        case StencilOp::Zero:
            return VK_STENCIL_OP_ZERO;
        case StencilOp::Replace:
            return VK_STENCIL_OP_REPLACE;
        case StencilOp::IncrementClamp:
            return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
        case StencilOp::DecrementClamp:
            return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
        case StencilOp::Invert:
            return VK_STENCIL_OP_INVERT;
        case StencilOp::Keep:
            break;
    }
    return VK_STENCIL_OP_KEEP;
}

VkCullModeFlags ToVkCullMode(CullMode Mode) noexcept {
    switch (Mode) {
        case CullMode::None:
            return VK_CULL_MODE_NONE;
        case CullMode::Front:
            return VK_CULL_MODE_FRONT_BIT;
        case CullMode::Back:
            break;
    }
    return VK_CULL_MODE_BACK_BIT;
}

VkPrimitiveTopology ToVkTopology(PrimitiveTopology Topology) noexcept {
    switch (Topology) {
        case PrimitiveTopology::LineList:
            return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
        case PrimitiveTopology::TriangleList:
            break;
    }
    return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
}

VkBufferUsageFlags ToVkBufferUsage(BufferUsage Usage) noexcept {
    VkBufferUsageFlags Flags = 0;
    if (HasBufferUsage(Usage, BufferUsage::Vertex)) {
        Flags |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    }
    if (HasBufferUsage(Usage, BufferUsage::Index)) {
        Flags |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    }
    if (HasBufferUsage(Usage, BufferUsage::Uniform)) {
        Flags |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    }
    if (HasBufferUsage(Usage, BufferUsage::Storage)) {
        Flags |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    }
    if (HasBufferUsage(Usage, BufferUsage::StagingSource)) {
        Flags |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    }
    if (HasBufferUsage(Usage, BufferUsage::StagingDestination)) {
        Flags |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    }
    if (HasBufferUsage(Usage, BufferUsage::ShaderDeviceAddress)) {
        Flags |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    }
    if (HasBufferUsage(Usage, BufferUsage::Indirect)) {
        Flags |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    }
    if (HasBufferUsage(Usage, BufferUsage::AccelerationStructureInput)) {
        Flags |= VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
    }
    return Flags;
}

VkImageUsageFlags ToVkImageUsage(TextureUsage Usage) noexcept {
    VkImageUsageFlags Flags = 0;
    if (HasTextureUsage(Usage, TextureUsage::Sampled)) {
        Flags |= VK_IMAGE_USAGE_SAMPLED_BIT;
    }
    if (HasTextureUsage(Usage, TextureUsage::Storage)) {
        Flags |= VK_IMAGE_USAGE_STORAGE_BIT;
    }
    if (HasTextureUsage(Usage, TextureUsage::ColorAttachment)) {
        Flags |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    }
    if (HasTextureUsage(Usage, TextureUsage::DepthStencilAttachment)) {
        Flags |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    }
    if (HasTextureUsage(Usage, TextureUsage::TransferSource)) {
        Flags |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    }
    if (HasTextureUsage(Usage, TextureUsage::TransferDestination)) {
        Flags |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    }
    return Flags;
}

}  // namespace plana::rhi
