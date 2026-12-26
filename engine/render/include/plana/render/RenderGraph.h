#pragma once

#include <functional>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/rhi/CommandList.h"
#include "plana/rhi/Device.h"
#include "plana/rhi/RhiTypes.h"

namespace plana::render {

// A texture whose barriers the render graph writes.
// A pass gets the index its shader samples only from PassBuilder::ReadTexture, so an undeclared read cannot reach a
// push constant.
class GraphTexture {
public:
    GraphTexture() = default;
    explicit GraphTexture(rhi::TextureHandle InHandle, u32 InMipLevels = 1, u32 InArrayLayers = 1) noexcept
        : Handle(InHandle)
        , MipLevels(InMipLevels)
        , ArrayLayers(InArrayLayers) {}

    GraphTexture(const GraphTexture&) = delete;
    GraphTexture& operator=(const GraphTexture&) = delete;
    GraphTexture(GraphTexture&&) noexcept = default;
    GraphTexture& operator=(GraphTexture&&) noexcept = default;
    ~GraphTexture() = default;

    // Replaces the old texture. A 2D texture keeps its shader index, because the Editor draws the viewport with an
    // index it read before the resize.
    [[nodiscard]] bool Create(
        rhi::Device& RhiDevice,
        const rhi::TextureDescription& Description,
        rhi::SamplerHandle Sampler
    );
    void Destroy(rhi::Device& RhiDevice);

    [[nodiscard]] bool IsValid() const noexcept {
        return Handle.IsValid();
    }
    [[nodiscard]] rhi::TextureHandle GetHandle() const noexcept {
        return Handle;
    }
    [[nodiscard]] rhi::ResourceState GetState() const noexcept {
        return State;
    }
    // For GPU tables and UI draws that are filled before the passes: the pass that samples the texture still calls
    // ReadTexture.
    [[nodiscard]] u32 GetIndexForGpuTable() const noexcept {
        return ShaderIndex;
    }

private:
    friend class RenderGraph;

    void ReleaseShaderIndex(rhi::Device& RhiDevice);

    rhi::TextureHandle Handle{};
    rhi::ResourceState State = rhi::ResourceState::Undefined;
    rhi::TextureDimension Dimension = rhi::TextureDimension::Texture2D;
    u32 ShaderIndex = rhi::Device::InvalidBindlessIndex;
    u32 MipLevels = 1;
    u32 ArrayLayers = 1;
};

// A buffer whose barriers the render graph writes: one that the GPU writes, or that is uploaded outside the graph.
// A pass gets the index its shader uses only from PassBuilder::ReadBuffer and WriteBuffer.
class GraphBuffer {
public:
    GraphBuffer() = default;
    explicit GraphBuffer(
        rhi::BufferHandle InHandle,
        rhi::ResourceState InState = rhi::ResourceState::Undefined
    ) noexcept
        : Handle(InHandle)
        , State(InState) {}

    GraphBuffer(const GraphBuffer&) = delete;
    GraphBuffer& operator=(const GraphBuffer&) = delete;
    GraphBuffer(GraphBuffer&&) noexcept = default;
    GraphBuffer& operator=(GraphBuffer&&) noexcept = default;
    ~GraphBuffer() = default;

    // Replaces the old buffer; its contents are lost.
    [[nodiscard]] bool Create(rhi::Device& RhiDevice, const rhi::BufferDescription& Description);
    // Replaces the old buffer and keeps its first KeptBytes. On failure the old buffer stays.
    [[nodiscard]] bool Grow(rhi::Device& RhiDevice, const rhi::BufferDescription& Description, u64 KeptBytes);
    [[nodiscard]] bool Upload(rhi::Device& RhiDevice, const void* Data, usize SizeBytes, usize OffsetBytes = 0);
    void Destroy(rhi::Device& RhiDevice);

    [[nodiscard]] bool IsValid() const noexcept {
        return Handle.IsValid();
    }
    [[nodiscard]] rhi::BufferHandle GetHandle() const noexcept {
        return Handle;
    }
    [[nodiscard]] rhi::ResourceState GetState() const noexcept {
        return State;
    }
    [[nodiscard]] u64 GetSizeBytes() const noexcept {
        return Size;
    }
    // For GPU tables that are filled before the passes: the pass that uses the buffer still calls ReadBuffer.
    [[nodiscard]] u32 GetIndexForGpuTable() const noexcept {
        return ShaderIndex;
    }

private:
    friend class RenderGraph;

    rhi::BufferHandle Handle{};
    rhi::ResourceState State = rhi::ResourceState::Undefined;
    rhi::ResourceState UploadedState = rhi::ResourceState::ShaderRead;
    u32 ShaderIndex = rhi::Device::InvalidBindlessIndex;
    u64 Size = 0;
};

class RenderGraph {
    struct TextureAccess;
    struct ColorAttachmentBinding;
    struct DepthAttachmentBinding;

public:
    class PassBuilder {
    public:
        explicit PassBuilder(u32 InPassIndex, RenderGraph& InGraph) noexcept
            : PassIndex(InPassIndex)
            , Graph(InGraph) {}

        void WriteClearedColor(GraphTexture& Target, core::Vec4 ClearColor);
        void WriteOverColor(GraphTexture& Target);
        void WriteOverColorSubresource(GraphTexture& Target, u32 MipLevel, u32 ArrayLayer);

        void WriteClearedDepth(GraphTexture& Target);
        void WriteOverDepth(GraphTexture& Target);
        void WriteClearedDepthSubresource(GraphTexture& Target, u32 MipLevel, u32 ArrayLayer);

        // Returns the index the shader samples the texture with.
        u32 ReadTexture(GraphTexture& Texture, rhi::ResourceState ReadState = rhi::ResourceState::ShaderRead);
        // Both return the index the shader uses the buffer with.
        u32 ReadBuffer(GraphBuffer& Buffer, rhi::ResourceState ReadState = rhi::ResourceState::ShaderRead);
        u32 WriteBuffer(GraphBuffer& Buffer, rhi::ResourceState WriteState = rhi::ResourceState::StorageReadWrite);
        void MarkSideEffect() noexcept;

    private:
        void AddColorAttachment(GraphTexture& Target, const ColorAttachmentBinding& Binding);
        void AddDepthAttachment(GraphTexture& Target, const DepthAttachmentBinding& Binding);
        void AddAttachmentAccess(const GraphTexture& Target, const TextureAccess& Access);

        u32 PassIndex = 0;
        RenderGraph& Graph;
    };

    RenderGraph() = default;

    void Reset();

    // What SetupFunction returns, usually the push constants with the indices of the declared uses, is handed to
    // ExecuteFunction after the command list.
    template <typename Setup, typename Execute>
    void AddPass(std::string Name, Setup&& SetupFunction, Execute&& ExecuteFunction) {
        PassBuilder Builder(BeginPass(std::move(Name)), *this);
        if constexpr (std::is_void_v<std::invoke_result_t<Setup&, PassBuilder&>>) {
            SetupFunction(Builder);
            Passes.back().ExecuteCallback = std::forward<Execute>(ExecuteFunction);
        } else {
            Passes.back().ExecuteCallback = [PassData = SetupFunction(Builder),
                                             Run = std::forward<Execute>(ExecuteFunction)](rhi::CommandList& Command) {
                Run(Command, PassData);
            };
        }
    }

    [[nodiscard]] bool Compile();
    void Execute(rhi::CommandList& Command, const rhi::Device& RhiDevice) const;

    [[nodiscard]] std::span<const u32> GetScheduledPassOrder() const noexcept {
        return ScheduledPassOrder;
    }
    [[nodiscard]] u32 GetCulledPassCount() const noexcept {
        return CulledPassCount;
    }
    [[nodiscard]] u32 GetTotalBarrierCount() const noexcept {
        return TotalSynthesizedBarriers;
    }
    [[nodiscard]] std::string_view GetPassName(u32 PassIndex) const noexcept;

    [[nodiscard]] core::Json Inspect() const;

private:
    struct TextureAccess {
        u32 Texture = 0;
        rhi::ResourceState State = rhi::ResourceState::ShaderRead;
        bool IsWrite = false;
        bool UseSubresource = false;
        u32 MipLevel = 0;
        u32 ArrayLayer = 0;
    };

    struct BufferAccess {
        u32 Buffer = 0;
        rhi::ResourceState State = rhi::ResourceState::ShaderRead;
        bool IsWrite = false;
    };

    struct ColorAttachmentBinding {
        rhi::TextureHandle Target{};
        bool ClearOnLoad = true;
        core::Vec4 ClearColor{0.0f};
        bool UseSubresource = false;
        u32 MipLevel = 0;
        u32 ArrayLayer = 0;
    };

    struct DepthAttachmentBinding {
        rhi::TextureHandle Target{};
        bool ClearOnLoad = true;
        f32 ClearDepth = 1.0f;
        bool UseSubresource = false;
        u32 MipLevel = 0;
        u32 ArrayLayer = 0;
    };

    struct PassNode {
        std::string Name;
        std::vector<TextureAccess> TextureAccesses;
        std::vector<BufferAccess> BufferAccesses;
        std::vector<ColorAttachmentBinding> ColorAttachments;
        bool HasDepthAttachment = false;
        DepthAttachmentBinding DepthAttachment{};
        bool HasSideEffect = false;
        bool Culled = false;
        std::function<void(rhi::CommandList&)> ExecuteCallback;

        std::vector<rhi::TextureBarrier> SynthesizedTextureBarriers;
        std::vector<rhi::BufferBarrier> SynthesizedBufferBarriers;
    };

    struct PassEdges;

    [[nodiscard]] u32 BeginPass(std::string Name);
    [[nodiscard]] u32 FindOrAddTexture(GraphTexture& Texture);
    [[nodiscard]] u32 FindOrAddBuffer(GraphBuffer& Buffer);

    [[nodiscard]] std::vector<u32> TextureSubresourceOffsets() const;
    [[nodiscard]] PassEdges BuildPassEdges(std::span<const u32> TextureSubOffsets) const;
    [[nodiscard]] std::vector<bool> FindLivePasses(const PassEdges& Edges) const;
    [[nodiscard]] bool SchedulePasses(const PassEdges& Edges, const std::vector<bool>& LivePasses);
    void SynthesizeBarriers(std::span<const u32> TextureSubOffsets);

    template <typename Function>
    void ForEachTextureSubresource(
        const TextureAccess& Access,
        std::span<const u32> TextureSubOffsets,
        Function&& Visit
    ) const;
    void TransitionTexture(
        PassNode& Pass,
        const TextureAccess& Access,
        u32 BaseOffset,
        std::vector<rhi::ResourceState>& CurrentTextureSubStates
    );
    void EmitOrMergeTextureBarrier(PassNode& Pass, const rhi::TextureBarrier& Barrier);
    rhi::ResourceState EmitOrMergeBufferBarrier(
        PassNode& Pass,
        rhi::BufferHandle Handle,
        rhi::ResourceState Before,
        rhi::ResourceState After
    );

    std::vector<GraphTexture*> Textures;
    std::vector<GraphBuffer*> Buffers;
    std::vector<PassNode> Passes;
    std::vector<u32> ScheduledPassOrder;
    u32 CulledPassCount = 0;
    u32 TotalSynthesizedBarriers = 0;
    bool Compiled = false;
};

}  // namespace plana::render
