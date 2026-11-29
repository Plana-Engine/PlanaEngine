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

    [[nodiscard]] constexpr bool IsValid() const noexcept { return Generation != 0; }
    constexpr bool operator==(const BufferHandle&) const noexcept = default;
};

struct TextureHandle {
    u32 Index = 0;
    u32 Generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return Generation != 0; }
    constexpr bool operator==(const TextureHandle&) const noexcept = default;
};

struct SamplerHandle {
    u32 Index = 0;
    u32 Generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return Generation != 0; }
    constexpr bool operator==(const SamplerHandle&) const noexcept = default;
};

struct ShaderHandle {
    u32 Index = 0;
    u32 Generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return Generation != 0; }
    constexpr bool operator==(const ShaderHandle&) const noexcept = default;
};

struct GraphicsPipelineHandle {
    u32 Index = 0;
    u32 Generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return Generation != 0; }
    constexpr bool operator==(const GraphicsPipelineHandle&) const noexcept = default;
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
};

[[nodiscard]] constexpr u32 GetFormatBytesPerPixel(Format Fmt) noexcept {
    switch (Fmt) {
        case Format::RGBA8Unorm:
        case Format::RGBA8Srgb:
        case Format::BGRA8Unorm:
        case Format::BGRA8Srgb:
        case Format::R32Float:
        case Format::D32Float:
            return 4;
        case Format::RG32Float:
            return 8;
        case Format::RGB32Float:
            return 12;
        case Format::RGBA32Float:
            return 16;
        case Format::Undefined:
        default:
            return 0;
    }
}

[[nodiscard]] constexpr bool IsDepthFormat(Format Fmt) noexcept {
    return Fmt == Format::D32Float;
}

enum class BufferUsage : u32 {
    None = 0,
    Vertex = 1u << 0,
    Index = 1u << 1,
    Uniform = 1u << 2,
    Storage = 1u << 3,
    StagingSrc = 1u << 4,
    StagingDst = 1u << 5,
    ShaderDeviceAddress = 1u << 6,
    Indirect = 1u << 7,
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
    TransferSrc = 1u << 4,
    TransferDst = 1u << 5,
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

// Explicit resource state for Vulkan 1.3 Synchronization2 & Render Graph v1 barrier synthesis.
enum class ResourceState : u8 {
    Undefined = 0,
    TransferSrc = 1,
    TransferDst = 2,
    VertexAndIndexBuffer = 3,
    ShaderRead = 4,
    StorageReadWrite = 5,
    ColorAttachment = 6,
    DepthAttachmentWrite = 7,
    DepthAttachmentRead = 8,
    Present = 9,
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

enum class PrimitiveTopology : u8 {
    TriangleList = 0,
    LineList = 1,
};

struct BufferDesc {
    u64 SizeBytes = 0;
    BufferUsage Usage = BufferUsage::None;
    MemoryUsage Memory = MemoryUsage::GpuOnly;
    std::string DebugName;
};

struct TextureDesc {
    u32 Width = 1;
    u32 Height = 1;
    u32 Depth = 1;
    u32 MipLevels = 1;
    Format PixelFormat = Format::RGBA8Unorm;
    TextureUsage Usage = TextureUsage::Sampled;
    std::string DebugName;
};

struct SamplerDesc {
    bool LinearFilter = true;
    bool AddressClamp = false;
    std::string DebugName;
};

struct VertexAttribute {
    u32 Location = 0;
    Format AttributeFormat = Format::RGB32Float;
    u32 OffsetBytes = 0;
};

struct GraphicsPipelineDesc {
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
    u32 PushConstantBytes = 0;
    std::string DebugName;
};

struct BufferBarrier {
    BufferHandle Buffer{};
    ResourceState Before = ResourceState::Undefined;
    ResourceState After = ResourceState::ShaderRead;
};

struct TextureBarrier {
    TextureHandle Texture{};
    ResourceState Before = ResourceState::Undefined;
    ResourceState After = ResourceState::ColorAttachment;
};

struct RenderAttachment {
    TextureHandle Texture{};
    bool LoadClear = true;
    bool Store = true;
    core::Vec4 ClearColor{0.04f, 0.05f, 0.08f, 1.0f};
    f32 ClearDepth = 1.0f;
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
    bool SupportsTimestampQueries = false;
    f32 TimestampPeriodNanos = 0.0f;
};

struct GpuPassTiming {
    std::string Name;
    f64 DurationMs = 0.0;
};

[[nodiscard]] const char* ResourceStateToString(ResourceState State) noexcept;
[[nodiscard]] const char* FormatToString(Format Fmt) noexcept;

}  // namespace plana::rhi
