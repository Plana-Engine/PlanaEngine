#pragma once

#include <functional>
#include <span>
#include <string>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/rhi/CommandList.h"
#include "plana/rhi/Device.h"
#include "plana/rhi/RhiTypes.h"

namespace plana::render {

struct RenderGraphTextureHandle {
    u32 Index = 0xFFFFFFFFu;
    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Index != 0xFFFFFFFFu;
    }
    constexpr bool operator==(const RenderGraphTextureHandle&) const noexcept = default;
};

struct RenderGraphBufferHandle {
    u32 Index = 0xFFFFFFFFu;
    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Index != 0xFFFFFFFFu;
    }
    constexpr bool operator==(const RenderGraphBufferHandle&) const noexcept = default;
};

using RenderGraphPassExecuteFunction = std::function<void(rhi::CommandList&)>;

// Declarative Render Graph v2:
// - Tracks virtual texture & buffer dependencies across Graphics, Compute, and Transfer passes
// - Supports per-mip / per-layer subresource attachments (CSM 2DArray layers, IBL Cubemap faces)
// - Performs dead-pass culling and topological pass scheduling
// - Automatically synthesizes Vulkan 1.3 Sync2 barriers (including Compute -> IndirectArgument)
class RenderGraph {
public:
    class PassBuilder {
    public:
        explicit PassBuilder(u32 InPassIndex, RenderGraph& InGraph) noexcept
            : PassIndex(InPassIndex)
            , Graph(InGraph) {}

        void WriteColor(
            RenderGraphTextureHandle Target,
            bool LoadClear = true,
            core::Vec4 ClearColor = core::Vec4{0.04f, 0.05f, 0.08f, 1.0f}
        );
        void WriteColorSubresource(
            RenderGraphTextureHandle Target,
            u32 MipLevel,
            u32 ArrayLayer,
            bool LoadClear = true,
            core::Vec4 ClearColor = core::Vec4{0.0f, 0.0f, 0.0f, 1.0f}
        );

        void WriteDepth(RenderGraphTextureHandle Target, bool LoadClear = true, f32 ClearDepth = 1.0f);
        void WriteDepthSubresource(
            RenderGraphTextureHandle Target,
            u32 MipLevel,
            u32 ArrayLayer,
            bool LoadClear = true,
            f32 ClearDepth = 1.0f
        );

        void ReadTexture(
            RenderGraphTextureHandle Texture,
            rhi::ResourceState ReadState = rhi::ResourceState::ShaderRead
        );
        void ReadBuffer(RenderGraphBufferHandle Buffer, rhi::ResourceState ReadState = rhi::ResourceState::ShaderRead);
        void WriteBuffer(
            RenderGraphBufferHandle Buffer,
            rhi::ResourceState WriteState = rhi::ResourceState::TransferDestination
        );
        void MarkSideEffect() noexcept;

    private:
        u32 PassIndex = 0;
        RenderGraph& Graph;
    };

    RenderGraph() = default;

    void Reset();

    [[nodiscard]] RenderGraphTextureHandle ImportTexture(
        std::string Name,
        rhi::TextureHandle Handle,
        rhi::ResourceState InitialState = rhi::ResourceState::Undefined,
        u32 MipLevels = 1,
        u32 ArrayLayers = 1
    );

    [[nodiscard]] RenderGraphBufferHandle ImportBuffer(
        std::string Name,
        rhi::BufferHandle Handle,
        rhi::ResourceState InitialState = rhi::ResourceState::Undefined
    );

    void AddPass(
        std::string Name,
        const std::function<void(PassBuilder&)>& SetupFunction,
        RenderGraphPassExecuteFunction ExecuteFunction
    );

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
    [[nodiscard]] rhi::ResourceState GetFinalTextureState(RenderGraphTextureHandle Handle) const noexcept;

    [[nodiscard]] core::Json Inspect() const;

private:
    struct TextureNode {
        std::string Name;
        rhi::TextureHandle Handle{};
        rhi::ResourceState InitialState = rhi::ResourceState::Undefined;
        rhi::ResourceState FinalState = rhi::ResourceState::Undefined;
        u32 MipLevels = 1;
        u32 ArrayLayers = 1;
    };

    struct BufferNode {
        std::string Name;
        rhi::BufferHandle Handle{};
        rhi::ResourceState InitialState = rhi::ResourceState::Undefined;
    };

    struct TextureAccess {
        RenderGraphTextureHandle Resource{};
        rhi::ResourceState State = rhi::ResourceState::ShaderRead;
        bool IsWrite = false;
        bool UseSubresource = false;
        u32 MipLevel = 0;
        u32 ArrayLayer = 0;
    };

    struct BufferAccess {
        RenderGraphBufferHandle Resource{};
        rhi::ResourceState State = rhi::ResourceState::ShaderRead;
        bool IsWrite = false;
    };

    struct ColorAttachmentBinding {
        RenderGraphTextureHandle Target{};
        bool LoadClear = true;
        core::Vec4 ClearColor{0.04f, 0.05f, 0.08f, 1.0f};
        bool UseSubresource = false;
        u32 MipLevel = 0;
        u32 ArrayLayer = 0;
    };

    struct DepthAttachmentBinding {
        RenderGraphTextureHandle Target{};
        bool LoadClear = true;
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
        RenderGraphPassExecuteFunction ExecuteCallback;

        std::vector<rhi::TextureBarrier> SynthesizedTextureBarriers;
        std::vector<rhi::BufferBarrier> SynthesizedBufferBarriers;
    };

    // Pass dependency edges, both directions (RenderGraph.cpp).
    struct PassEdges;

    // Compile's steps, in order.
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

    std::vector<TextureNode> Textures;
    std::vector<BufferNode> Buffers;
    std::vector<PassNode> Passes;
    std::vector<u32> ScheduledPassOrder;
    u32 CulledPassCount = 0;
    u32 TotalSynthesizedBarriers = 0;
    bool Compiled = false;
};

}  // namespace plana::render
