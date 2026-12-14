#pragma once

#include <array>
#include <string>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::rhi {

struct BufferHandle {
    u32 Index = 0;
    u32 Generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Generation != 0;
    }
    constexpr bool operator==(const BufferHandle&) const noexcept = default;
};

struct TextureHandle {
    u32 Index = 0;
    u32 Generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Generation != 0;
    }
    constexpr bool operator==(const TextureHandle&) const noexcept = default;
};

struct SamplerHandle {
    u32 Index = 0;
    u32 Generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Generation != 0;
    }
    constexpr bool operator==(const SamplerHandle&) const noexcept = default;
};

struct ShaderHandle {
    u32 Index = 0;
    u32 Generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Generation != 0;
    }
    constexpr bool operator==(const ShaderHandle&) const noexcept = default;
};

struct GraphicsPipelineHandle {
    u32 Index = 0;
    u32 Generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Generation != 0;
    }
    constexpr bool operator==(const GraphicsPipelineHandle&) const noexcept = default;
};

struct ComputePipelineHandle {
    u32 Index = 0;
    u32 Generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Generation != 0;
    }
    constexpr bool operator==(const ComputePipelineHandle&) const noexcept = default;
};

// A bottom-level (one mesh's triangles) or top-level (instances of bottom-level ones) acceleration structure for
// ray queries (DeviceProperties::SupportsRayQuery).
struct AccelerationStructureHandle {
    u32 Index = 0;
    u32 Generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Generation != 0;
    }
    constexpr bool operator==(const AccelerationStructureHandle&) const noexcept = default;
};

enum class Format : u8 {
    Undefined = 0,
    RGBA8Unorm = 1,
    RGBA8Srgb = 2,
    BGRA8Unorm = 3,
    BGRA8Srgb = 4,
    R32Float = 5,
    RG32Float = 6,
    RGB32Float = 7,
    RGBA32Float = 8,
    D32Float = 9,
    R8Unorm = 10,
    RG8Unorm = 11,
    R16Float = 12,
    RG16Float = 13,
    RGBA16Float = 14,
    D32FloatS8Uint = 15,
    // Block-compressed (4x4 texel blocks): sampled-only, never render targets or storage images.
    BC5Unorm = 16,
    BC7Unorm = 17,
    BC7Srgb = 18,
};

// How a format stores texels: BytesPerBlock bytes for each BlockSize x BlockSize square (BlockSize 1 = one texel).
struct FormatBlock {
    u32 BlockSize = 1;
    u32 BytesPerBlock = 0;
};

[[nodiscard]] constexpr FormatBlock GetFormatBlock(Format PixelFormat) noexcept {
    switch (PixelFormat) {
        case Format::R8Unorm:
            return {.BytesPerBlock = 1};
        case Format::RG8Unorm:
        case Format::R16Float:
            return {.BytesPerBlock = 2};
        case Format::RGBA8Unorm:
        case Format::RGBA8Srgb:
        case Format::BGRA8Unorm:
        case Format::BGRA8Srgb:
        case Format::R32Float:
        case Format::D32Float:
        case Format::RG16Float:
            return {.BytesPerBlock = 4};
        case Format::RG32Float:
        case Format::RGBA16Float:
        case Format::D32FloatS8Uint:
            return {.BytesPerBlock = 8};
        case Format::RGB32Float:
            return {.BytesPerBlock = 12};
        case Format::RGBA32Float:
            return {.BytesPerBlock = 16};
        case Format::BC5Unorm:
        case Format::BC7Unorm:
        case Format::BC7Srgb:
            return {.BlockSize = 4, .BytesPerBlock = 16};
        case Format::Undefined:
            break;
    }
    return {};
}

// Bytes of a Width x Height x Depth texel region in PixelFormat (partial edge blocks count whole); 0 if undefined.
[[nodiscard]] constexpr u64 GetFormatRegionBytes(Format PixelFormat, u32 Width, u32 Height, u32 Depth = 1) noexcept {
    const FormatBlock Block = GetFormatBlock(PixelFormat);
    const u64 BlocksWide = (static_cast<u64>(Width) + Block.BlockSize - 1u) / Block.BlockSize;
    const u64 BlocksHigh = (static_cast<u64>(Height) + Block.BlockSize - 1u) / Block.BlockSize;
    return BlocksWide * BlocksHigh * Depth * Block.BytesPerBlock;
}

[[nodiscard]] constexpr bool IsDepthFormat(Format PixelFormat) noexcept {
    return PixelFormat == Format::D32Float || PixelFormat == Format::D32FloatS8Uint;
}

[[nodiscard]] constexpr bool HasStencilAspect(Format PixelFormat) noexcept {
    return PixelFormat == Format::D32FloatS8Uint;
}

enum class TextureDimension : u8 {
    Texture2D = 0,
    Texture2DArray = 1,
    TextureCube = 2,
    Texture3D = 3,
};

enum class BufferUsage : u32 {
    None = 0,
    Vertex = 1u << 0,
    Index = 1u << 1,
    Uniform = 1u << 2,
    Storage = 1u << 3,
    StagingSource = 1u << 4,
    StagingDestination = 1u << 5,
    ShaderDeviceAddress = 1u << 6,
    Indirect = 1u << 7,
    // Vertices or indices a bottom-level acceleration structure is built from (ignored without ray query support).
    AccelerationStructureInput = 1u << 8,
};

[[nodiscard]] constexpr BufferUsage operator|(BufferUsage Lhs, BufferUsage Rhs) noexcept {
    return static_cast<BufferUsage>(static_cast<u32>(Lhs) | static_cast<u32>(Rhs));
}

[[nodiscard]] constexpr BufferUsage operator&(BufferUsage Lhs, BufferUsage Rhs) noexcept {
    return static_cast<BufferUsage>(static_cast<u32>(Lhs) & static_cast<u32>(Rhs));
}

[[nodiscard]] constexpr bool HasBufferUsage(BufferUsage Flags, BufferUsage Bit) noexcept {
    return (static_cast<u32>(Flags) & static_cast<u32>(Bit)) != 0;
}

enum class MemoryUsage : u8 {
    GpuOnly = 0,
    CpuToGpu = 1,
    GpuToCpu = 2,
};

enum class TextureUsage : u32 {
    None = 0,
    Sampled = 1u << 0,
    Storage = 1u << 1,
    ColorAttachment = 1u << 2,
    DepthStencilAttachment = 1u << 3,
    TransferSource = 1u << 4,
    TransferDestination = 1u << 5,
};

[[nodiscard]] constexpr TextureUsage operator|(TextureUsage Lhs, TextureUsage Rhs) noexcept {
    return static_cast<TextureUsage>(static_cast<u32>(Lhs) | static_cast<u32>(Rhs));
}

[[nodiscard]] constexpr TextureUsage operator&(TextureUsage Lhs, TextureUsage Rhs) noexcept {
    return static_cast<TextureUsage>(static_cast<u32>(Lhs) & static_cast<u32>(Rhs));
}

[[nodiscard]] constexpr bool HasTextureUsage(TextureUsage Flags, TextureUsage Bit) noexcept {
    return (static_cast<u32>(Flags) & static_cast<u32>(Bit)) != 0;
}

// Explicit resource state for Vulkan 1.3 Synchronization2 & Render Graph v2 barrier synthesis.
enum class ResourceState : u8 {
    Undefined = 0,
    TransferSource = 1,
    TransferDestination = 2,
    VertexAndIndexBuffer = 3,
    ShaderRead = 4,
    StorageReadWrite = 5,
    ColorAttachment = 6,
    DepthAttachmentWrite = 7,
    DepthAttachmentRead = 8,
    Present = 9,
    IndirectArgument = 10,
};

enum class ShaderStage : u8 {
    Vertex = 0,
    Fragment = 1,
    Compute = 2,
};

enum class CullMode : u8 {
    None = 0,
    Back = 1,
    Front = 2,
};

enum class CompareOp : u8 {
    Never = 0,
    Less = 1,
    LessOrEqual = 2,
    Equal = 3,
    Greater = 4,
    GreaterOrEqual = 5,
    Always = 6,
};

enum class StencilOp : u8 {
    Keep = 0,
    Zero = 1,
    Replace = 2,
    IncrementClamp = 3,
    DecrementClamp = 4,
    Invert = 5,
};

// Static (pipeline-baked) stencil test state applied identically to front and back faces.
struct StencilState {
    bool Enable = false;
    CompareOp Compare = CompareOp::Always;
    StencilOp PassOp = StencilOp::Keep;
    StencilOp FailOp = StencilOp::Keep;
    StencilOp DepthFailOp = StencilOp::Keep;
    u8 ReadMask = 0xFFu;
    u8 WriteMask = 0xFFu;
    u8 Reference = 0u;
};

enum class PrimitiveTopology : u8 {
    TriangleList = 0,
    LineList = 1,
};

// Matches Vulkan VkDrawIndexedIndirectCommand binary layout (20 bytes).
struct DrawIndexedIndirectCommand {
    u32 IndexCount = 0;
    u32 InstanceCount = 0;
    u32 FirstIndex = 0;
    i32 VertexOffset = 0;
    u32 FirstInstance = 0;
};
static_assert(
    sizeof(DrawIndexedIndirectCommand) == 20,
    "DrawIndexedIndirectCommand must match VkDrawIndexedIndirectCommand (20 bytes)"
);

struct BufferDescription {
    u64 SizeBytes = 0;
    BufferUsage Usage = BufferUsage::None;
    MemoryUsage Memory = MemoryUsage::GpuOnly;
    std::string DebugName;
};

struct TextureDescription {
    u32 Width = 1;
    u32 Height = 1;
    u32 Depth = 1;
    u32 MipLevels = 1;
    u32 ArrayLayers = 1;
    TextureDimension Dimension = TextureDimension::Texture2D;
    Format PixelFormat = Format::RGBA8Unorm;
    TextureUsage Usage = TextureUsage::Sampled;
    std::string DebugName;
};

struct TextureUploadSlice {
    u32 MipLevel = 0;
    u32 ArrayLayer = 0;
    const void* Pixels = nullptr;
    usize SizeBytes = 0;
};

struct SamplerDescription {
    bool LinearFilter = true;
    bool LinearMipFilter = true;
    bool AddressClamp = false;
    bool AddressBorderWhite = false;
    f32 MaxAnisotropy = 1.0f;
    f32 MinLod = 0.0f;
    f32 MaxLod = 16.0f;
    bool CompareEnable = false;
    CompareOp Compare = CompareOp::LessOrEqual;
    std::string DebugName;
};

struct VertexAttribute {
    u32 Location = 0;
    Format AttributeFormat = Format::RGB32Float;
    u32 OffsetBytes = 0;
};

struct GraphicsPipelineDescription {
    ShaderHandle VertexShader{};
    ShaderHandle FragmentShader{};
    std::vector<VertexAttribute> VertexAttributes;
    u32 VertexStrideBytes = 0;
    std::vector<Format> ColorAttachmentFormats;
    Format DepthAttachmentFormat = Format::Undefined;
    bool DepthTestEnable = false;
    bool DepthWriteEnable = false;
    CompareOp DepthCompare = CompareOp::LessOrEqual;
    CullMode Cull = CullMode::Back;
    PrimitiveTopology Topology = PrimitiveTopology::TriangleList;
    bool Wireframe = false;
    bool AlphaBlendEnable = false;
    // dst.rgb * src.a + src.rgb (destination alpha kept): applies (in-scatter, transmittance) from a fog pass.
    bool TransmittanceBlendEnable = false;
    bool DepthClampEnable = false;
    bool DepthBiasEnable = false;
    f32 DepthBiasConstantFactor = 0.0f;
    f32 DepthBiasSlopeFactor = 0.0f;
    StencilState Stencil{};
    u32 PushConstantBytes = 0;
    std::string DebugName;
};

// The triangles of one mesh for a bottom-level acceleration structure: 32-bit indices, and each vertex starting with
// its float3 position. Index values count from VertexOffsetBytes.
struct BottomLevelGeometryDescription {
    BufferHandle VertexBuffer{};
    u64 VertexOffsetBytes = 0;
    u32 VertexStrideBytes = 0;
    u32 VertexCount = 0;
    BufferHandle IndexBuffer{};
    u64 IndexOffsetBytes = 0;
    u32 IndexCount = 0;
    std::string DebugName;
};

// One instance of a top-level acceleration structure.
struct AccelerationStructureInstance {
    // Object-to-world transform, 3 rows of 4 (rotation and scale, then translation in the last column).
    std::array<f32, 12> Transform{1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
    // What shaders read back for a hit (InstanceID()); 24 bits.
    u32 CustomIndex = 0;
    u8 Mask = 0xFFu;
    AccelerationStructureHandle BottomLevel{};
};

struct ComputePipelineDescription {
    ShaderHandle ComputeShader{};
    u32 PushConstantBytes = 0;
    std::string DebugName;
};

struct BufferBarrier {
    BufferHandle Buffer{};
    ResourceState Before = ResourceState::Undefined;
    ResourceState After = ResourceState::ShaderRead;
    ResourceState ExtraAfter = ResourceState::Undefined;
};

struct TextureBarrier {
    TextureHandle Texture{};
    ResourceState Before = ResourceState::Undefined;
    ResourceState After = ResourceState::ColorAttachment;
    u32 BaseMipLevel = 0;
    u32 MipLevelCount = 0xFFFFFFFFu;
    u32 BaseArrayLayer = 0;
    u32 ArrayLayerCount = 0xFFFFFFFFu;
};

struct RenderAttachment {
    TextureHandle Texture{};
    bool LoadClear = true;
    bool Store = true;
    core::Vec4 ClearColor{0.04f, 0.05f, 0.08f, 1.0f};
    f32 ClearDepth = 1.0f;
    u32 ClearStencil = 0;
    bool UseSubresource = false;
    u32 MipLevel = 0;
    u32 ArrayLayer = 0;
};

struct RenderingInfo {
    u32 RenderAreaWidth = 0;
    u32 RenderAreaHeight = 0;
    std::vector<RenderAttachment> ColorAttachments;
    bool HasDepthAttachment = false;
    RenderAttachment DepthAttachment{};
};

struct ValidationStats {
    u64 ErrorCount = 0;
    u64 WarningCount = 0;
    u64 InfoCount = 0;
    std::vector<std::string> Messages;
};

struct DeviceProperties {
    std::string DeviceName;
    u32 VendorId = 0;
    u32 DeviceId = 0;
    u32 ApiVersionMajor = 0;
    u32 ApiVersionMinor = 0;
    u32 ApiVersionPatch = 0;
    bool IsDiscreteGpu = false;
    bool IsSoftwareRasterizer = false;
    bool SupportsDynamicRendering = false;
    bool SupportsSynchronization2 = false;
    bool SupportsBindless = false;
    bool SupportsBufferDeviceAddress = false;
    bool SupportsDrawIndirectCount = false;
    bool SupportsMultiDrawIndirect = false;
    bool SupportsSamplerAnisotropy = false;
    bool SupportsDepthClamp = false;
    bool SupportsWireframe = false;
    bool SupportsTimestampQueries = false;
    // Acceleration structures and inline ray queries in shaders (VK_KHR_acceleration_structure + VK_KHR_ray_query).
    bool SupportsRayQuery = false;
    f32 MaxSamplerAnisotropy = 1.0f;
    f32 TimestampPeriodNs = 0.0f;
    u64 MaxStorageBufferRange = 134217728ULL;
};

struct GpuPassTiming {
    std::string Name;
    f64 DurationMs = 0.0;
};

}  // namespace plana::rhi
