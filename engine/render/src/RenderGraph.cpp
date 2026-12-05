#include "plana/render/RenderGraph.h"

#include <algorithm>
#include <nlohmann/json.hpp>
#include <queue>

#include "plana/core/Assert.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Profiler.h"

namespace plana::render {

namespace {

constexpr bool IsWriteResourceState(rhi::ResourceState State) noexcept {
    switch (State) {
        case rhi::ResourceState::TransferDestination:
        case rhi::ResourceState::StorageReadWrite:
        case rhi::ResourceState::ColorAttachment:
        case rhi::ResourceState::DepthAttachmentWrite:
            return true;
        case rhi::ResourceState::Undefined:
        case rhi::ResourceState::TransferSource:
        case rhi::ResourceState::VertexAndIndexBuffer:
        case rhi::ResourceState::ShaderRead:
        case rhi::ResourceState::DepthAttachmentRead:
        case rhi::ResourceState::Present:
        case rhi::ResourceState::IndirectArgument:
            break;
    }
    return false;
}

}  // namespace

void RenderGraph::PassBuilder::WriteColor(RenderGraphTextureHandle Target, bool LoadClear, core::Vec4 ClearColor) {
    PLANA_ASSERT(
        Target.IsValid() && Target.Index < Graph.Textures.size(),
        "Invalid RenderGraphTextureHandle in WriteColor"
    );
    PassNode& Pass = Graph.Passes[PassIndex];
    Pass.ColorAttachments.push_back(
        ColorAttachmentBinding{
            .Target = Target,
            .LoadClear = LoadClear,
            .ClearColor = ClearColor,
            .UseSubresource = false,
            .MipLevel = 0,
            .ArrayLayer = 0,
        }
    );
    Pass.TextureAccesses.push_back(
        TextureAccess{
            .Resource = Target,
            .State = rhi::ResourceState::ColorAttachment,
            .IsWrite = true,
        }
    );
}

void RenderGraph::PassBuilder::WriteColorSubresource(
    RenderGraphTextureHandle Target,
    u32 MipLevel,
    u32 ArrayLayer,
    bool LoadClear,
    core::Vec4 ClearColor
) {
    PLANA_ASSERT(
        Target.IsValid() && Target.Index < Graph.Textures.size(),
        "Invalid RenderGraphTextureHandle in WriteColorSubresource"
    );
    TextureNode& TargetNode = Graph.Textures[Target.Index];
    TargetNode.MipLevels = std::max(TargetNode.MipLevels, MipLevel + 1u);
    TargetNode.ArrayLayers = std::max(TargetNode.ArrayLayers, ArrayLayer + 1u);

    PassNode& Pass = Graph.Passes[PassIndex];
    Pass.ColorAttachments.push_back(
        ColorAttachmentBinding{
            .Target = Target,
            .LoadClear = LoadClear,
            .ClearColor = ClearColor,
            .UseSubresource = true,
            .MipLevel = MipLevel,
            .ArrayLayer = ArrayLayer,
        }
    );
    Pass.TextureAccesses.push_back(
        TextureAccess{
            .Resource = Target,
            .State = rhi::ResourceState::ColorAttachment,
            .IsWrite = true,
            .UseSubresource = true,
            .MipLevel = MipLevel,
            .ArrayLayer = ArrayLayer,
        }
    );
}

void RenderGraph::PassBuilder::WriteDepth(RenderGraphTextureHandle Target, bool LoadClear, f32 ClearDepth) {
    PLANA_ASSERT(
        Target.IsValid() && Target.Index < Graph.Textures.size(),
        "Invalid RenderGraphTextureHandle in WriteDepth"
    );
    PassNode& Pass = Graph.Passes[PassIndex];
    Pass.HasDepthAttachment = true;
    Pass.DepthAttachment = DepthAttachmentBinding{
        .Target = Target,
        .LoadClear = LoadClear,
        .ClearDepth = ClearDepth,
        .UseSubresource = false,
        .MipLevel = 0,
        .ArrayLayer = 0,
    };
    Pass.TextureAccesses.push_back(
        TextureAccess{
            .Resource = Target,
            .State = rhi::ResourceState::DepthAttachmentWrite,
            .IsWrite = true,
        }
    );
}

void RenderGraph::PassBuilder::WriteDepthSubresource(
    RenderGraphTextureHandle Target,
    u32 MipLevel,
    u32 ArrayLayer,
    bool LoadClear,
    f32 ClearDepth
) {
    PLANA_ASSERT(
        Target.IsValid() && Target.Index < Graph.Textures.size(),
        "Invalid RenderGraphTextureHandle in WriteDepthSubresource"
    );
    TextureNode& TargetNode = Graph.Textures[Target.Index];
    TargetNode.MipLevels = std::max(TargetNode.MipLevels, MipLevel + 1u);
    TargetNode.ArrayLayers = std::max(TargetNode.ArrayLayers, ArrayLayer + 1u);

    PassNode& Pass = Graph.Passes[PassIndex];
    Pass.HasDepthAttachment = true;
    Pass.DepthAttachment = DepthAttachmentBinding{
        .Target = Target,
        .LoadClear = LoadClear,
        .ClearDepth = ClearDepth,
        .UseSubresource = true,
        .MipLevel = MipLevel,
        .ArrayLayer = ArrayLayer,
    };
    Pass.TextureAccesses.push_back(
        TextureAccess{
            .Resource = Target,
            .State = rhi::ResourceState::DepthAttachmentWrite,
            .IsWrite = true,
            .UseSubresource = true,
            .MipLevel = MipLevel,
            .ArrayLayer = ArrayLayer,
        }
    );
}

void RenderGraph::PassBuilder::ReadTexture(RenderGraphTextureHandle Texture, rhi::ResourceState ReadState) {
    PLANA_ASSERT(
        Texture.IsValid() && Texture.Index < Graph.Textures.size(),
        "Invalid RenderGraphTextureHandle in ReadTexture"
    );
    auto& Accesses = Graph.Passes[PassIndex].TextureAccesses;
    const bool Duplicate = std::ranges::any_of(Accesses, [&](const TextureAccess& Existing) {
        return Existing.Resource == Texture && Existing.State == ReadState && !Existing.IsWrite;
    });
    if (!Duplicate) {
        Accesses.push_back(
            TextureAccess{
                .Resource = Texture,
                .State = ReadState,
                .IsWrite = false,
            }
        );
    }
}

void RenderGraph::PassBuilder::WriteTexture(RenderGraphTextureHandle Texture, rhi::ResourceState WriteState) {
    PLANA_ASSERT(
        Texture.IsValid() && Texture.Index < Graph.Textures.size(),
        "Invalid RenderGraphTextureHandle in WriteTexture"
    );
    Graph.Passes[PassIndex].TextureAccesses.push_back(
        TextureAccess{
            .Resource = Texture,
            .State = WriteState,
            .IsWrite = true,
        }
    );
}

void RenderGraph::PassBuilder::ReadBuffer(RenderGraphBufferHandle Buffer, rhi::ResourceState ReadState) {
    PLANA_ASSERT(
        Buffer.IsValid() && Buffer.Index < Graph.Buffers.size(),
        "Invalid RenderGraphBufferHandle in ReadBuffer"
    );
    auto& Accesses = Graph.Passes[PassIndex].BufferAccesses;
    const bool Duplicate = std::ranges::any_of(Accesses, [&](const BufferAccess& Existing) {
        return Existing.Resource == Buffer && Existing.State == ReadState && !Existing.IsWrite;
    });
    if (!Duplicate) {
        Accesses.push_back(
            BufferAccess{
                .Resource = Buffer,
                .State = ReadState,
                .IsWrite = false,
            }
        );
    }
}

void RenderGraph::PassBuilder::WriteBuffer(RenderGraphBufferHandle Buffer, rhi::ResourceState WriteState) {
    PLANA_ASSERT(
        Buffer.IsValid() && Buffer.Index < Graph.Buffers.size(),
        "Invalid RenderGraphBufferHandle in WriteBuffer"
    );
    Graph.Passes[PassIndex].BufferAccesses.push_back(
        BufferAccess{
            .Resource = Buffer,
            .State = WriteState,
            .IsWrite = true,
        }
    );
}

void RenderGraph::PassBuilder::MarkSideEffect() noexcept {
    Graph.Passes[PassIndex].HasSideEffect = true;
}

void RenderGraph::Reset() {
    Textures.clear();
    Buffers.clear();
    Passes.clear();
    ScheduledPassOrder.clear();
    CulledPassCount = 0;
    TotalSynthesizedBarriers = 0;
    Compiled = false;
}

RenderGraphTextureHandle RenderGraph::ImportTexture(
    std::string Name,
    rhi::TextureHandle Handle,
    rhi::ResourceState InitialState,
    u32 MipLevels,
    u32 ArrayLayers
) {
    Compiled = false;
    const auto Index = static_cast<u32>(Textures.size());
    Textures.push_back(
        TextureNode{
            .Name = std::move(Name),
            .Handle = Handle,
            .InitialState = InitialState,
            .FinalState = InitialState,
            .MipLevels = std::max(1u, MipLevels),
            .ArrayLayers = std::max(1u, ArrayLayers),
        }
    );
    return RenderGraphTextureHandle{.Index = Index};
}

RenderGraphBufferHandle RenderGraph::ImportBuffer(
    std::string Name,
    rhi::BufferHandle Handle,
    rhi::ResourceState InitialState
) {
    Compiled = false;
    const auto Index = static_cast<u32>(Buffers.size());
    Buffers.push_back(
        BufferNode{
            .Name = std::move(Name),
            .Handle = Handle,
            .InitialState = InitialState,
        }
    );
    return RenderGraphBufferHandle{.Index = Index};
}

void RenderGraph::AddPass(
    std::string Name,
    const std::function<void(PassBuilder&)>& SetupFunction,
    RenderGraphPassExecuteFunction ExecuteFunction
) {
    Compiled = false;
    const auto PassIndex = static_cast<u32>(Passes.size());
    Passes.push_back(
        PassNode{
            .Name = std::move(Name),
            .ExecuteCallback = std::move(ExecuteFunction),
        }
    );

    if (SetupFunction) {
        PassBuilder Builder(PassIndex, *this);
        SetupFunction(Builder);
    }
}

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
bool RenderGraph::Compile() {
    PLANA_PROFILE_SCOPE("RenderGraph::Compile");
    ScheduledPassOrder.clear();
    CulledPassCount = 0;
    TotalSynthesizedBarriers = 0;
    Compiled = false;

    const auto PassCount = static_cast<u32>(Passes.size());
    if (PassCount == 0) {
        Compiled = true;
        return true;
    }

    // 1. Build producer -> consumer DAG edges across passes.
    std::vector<std::vector<u32>> ForwardEdges(PassCount);
    std::vector<std::vector<u32>> ReverseEdges(PassCount);

    auto AddUniqueEdge = [&](u32 FromPass, u32 ToPass) {
        if (FromPass == ToPass) {
            return;
        }
        auto& Adj = ForwardEdges[FromPass];
        if (std::ranges::find(Adj, ToPass) == Adj.end()) {
            Adj.push_back(ToPass);
            ReverseEdges[ToPass].push_back(FromPass);
        }
    };

    // Flatten per-(texture, mip, layer) subresource indices so independent array/cubemap slices
    // do not create false WAW dependencies or stomp sibling slice layouts.
    std::vector<u32> TextureSubOffsets(Textures.size() + 1u, 0u);
    for (usize TextureIndex = 0; TextureIndex < Textures.size(); ++TextureIndex) {
        const u32 SubCount =
            std::max(1u, Textures[TextureIndex].MipLevels) * std::max(1u, Textures[TextureIndex].ArrayLayers);
        TextureSubOffsets[TextureIndex + 1u] = TextureSubOffsets[TextureIndex] + SubCount;
    }
    const u32 TotalTextureSubresources = TextureSubOffsets.back();

    auto ForEachTextureSubresource = [&](const TextureAccess& Access, auto&& Function) {
        const u32 TextureIndex = Access.Resource.Index;
        const TextureNode& Node = Textures[TextureIndex];
        const u32 BaseOffset = TextureSubOffsets[TextureIndex];
        const u32 Layers = std::max(1u, Node.ArrayLayers);
        const u32 SubCount = std::max(1u, Node.MipLevels) * Layers;
        if (Access.UseSubresource) {
            const u32 LocalIndex = Access.MipLevel * Layers + Access.ArrayLayer;
            if (LocalIndex < SubCount) {
                Function(BaseOffset + LocalIndex);
            }
        } else {
            for (u32 LocalIndex = 0; LocalIndex < SubCount; ++LocalIndex) {
                Function(BaseOffset + LocalIndex);
            }
        }
    };

    std::vector<u32> FirstTextureWriter(TotalTextureSubresources, 0xFFFFFFFFu);
    std::vector<u32> FirstBufferWriter(Buffers.size(), 0xFFFFFFFFu);
    for (u32 PassIndex = 0; PassIndex < PassCount; ++PassIndex) {
        for (const TextureAccess& Access : Passes[PassIndex].TextureAccesses) {
            if (Access.IsWrite) {
                ForEachTextureSubresource(Access, [&](u32 SubGlobalIndex) {
                    if (FirstTextureWriter[SubGlobalIndex] == 0xFFFFFFFFu) {
                        FirstTextureWriter[SubGlobalIndex] = PassIndex;
                    }
                });
            }
        }
        for (const BufferAccess& Access : Passes[PassIndex].BufferAccesses) {
            if (Access.IsWrite && FirstBufferWriter[Access.Resource.Index] == 0xFFFFFFFFu) {
                FirstBufferWriter[Access.Resource.Index] = PassIndex;
            }
        }
    }

    std::vector<u32> LastTextureWriter(TotalTextureSubresources, 0xFFFFFFFFu);
    std::vector<std::vector<u32>> ActiveTextureReaders(TotalTextureSubresources);
    std::vector<std::vector<u32>> DeferredFirstWriteTextureReaders(TotalTextureSubresources);

    std::vector<u32> LastBufferWriter(Buffers.size(), 0xFFFFFFFFu);
    std::vector<std::vector<u32>> ActiveBufferReaders(Buffers.size());
    std::vector<std::vector<u32>> DeferredFirstWriteBufferReaders(Buffers.size());

    for (u32 PassIndex = 0; PassIndex < PassCount; ++PassIndex) {
        PassNode& Pass = Passes[PassIndex];
        Pass.SynthesizedTextureBarriers.clear();
        Pass.SynthesizedBufferBarriers.clear();
        Pass.Culled = false;

        for (const TextureAccess& Access : Pass.TextureAccesses) {
            const u32 TextureIndex = Access.Resource.Index;
            ForEachTextureSubresource(Access, [&](u32 SubGlobalIndex) {
                if (Access.IsWrite) {
                    if (LastTextureWriter[SubGlobalIndex] != 0xFFFFFFFFu) {
                        AddUniqueEdge(LastTextureWriter[SubGlobalIndex], PassIndex);
                    }
                    for (u32 PreviousReader : ActiveTextureReaders[SubGlobalIndex]) {
                        AddUniqueEdge(PreviousReader, PassIndex);
                    }
                    ActiveTextureReaders[SubGlobalIndex].clear();
                    if (PassIndex == FirstTextureWriter[SubGlobalIndex] &&
                        !DeferredFirstWriteTextureReaders[SubGlobalIndex].empty()) {
                        ActiveTextureReaders[SubGlobalIndex] =
                            std::move(DeferredFirstWriteTextureReaders[SubGlobalIndex]);
                        DeferredFirstWriteTextureReaders[SubGlobalIndex].clear();
                    }
                    LastTextureWriter[SubGlobalIndex] = PassIndex;
                } else {
                    if (LastTextureWriter[SubGlobalIndex] != 0xFFFFFFFFu) {
                        AddUniqueEdge(LastTextureWriter[SubGlobalIndex], PassIndex);
                        ActiveTextureReaders[SubGlobalIndex].push_back(PassIndex);
                    } else if (
                        Textures[TextureIndex].InitialState == rhi::ResourceState::Undefined &&
                        FirstTextureWriter[SubGlobalIndex] != 0xFFFFFFFFu
                    ) {
                        AddUniqueEdge(FirstTextureWriter[SubGlobalIndex], PassIndex);
                        DeferredFirstWriteTextureReaders[SubGlobalIndex].push_back(PassIndex);
                    } else {
                        ActiveTextureReaders[SubGlobalIndex].push_back(PassIndex);
                    }
                }
            });
        }

        for (const BufferAccess& Access : Pass.BufferAccesses) {
            const u32 BufferIndex = Access.Resource.Index;
            if (Access.IsWrite) {
                if (LastBufferWriter[BufferIndex] != 0xFFFFFFFFu) {
                    AddUniqueEdge(LastBufferWriter[BufferIndex], PassIndex);
                }
                for (u32 PreviousReader : ActiveBufferReaders[BufferIndex]) {
                    AddUniqueEdge(PreviousReader, PassIndex);
                }
                ActiveBufferReaders[BufferIndex].clear();
                if (PassIndex == FirstBufferWriter[BufferIndex] &&
                    !DeferredFirstWriteBufferReaders[BufferIndex].empty()) {
                    ActiveBufferReaders[BufferIndex] = std::move(DeferredFirstWriteBufferReaders[BufferIndex]);
                    DeferredFirstWriteBufferReaders[BufferIndex].clear();
                }
                LastBufferWriter[BufferIndex] = PassIndex;
            } else {
                if (LastBufferWriter[BufferIndex] != 0xFFFFFFFFu) {
                    AddUniqueEdge(LastBufferWriter[BufferIndex], PassIndex);
                    ActiveBufferReaders[BufferIndex].push_back(PassIndex);
                } else if (
                    Buffers[BufferIndex].InitialState == rhi::ResourceState::Undefined &&
                    FirstBufferWriter[BufferIndex] != 0xFFFFFFFFu
                ) {
                    AddUniqueEdge(FirstBufferWriter[BufferIndex], PassIndex);
                    DeferredFirstWriteBufferReaders[BufferIndex].push_back(PassIndex);
                } else {
                    ActiveBufferReaders[BufferIndex].push_back(PassIndex);
                }
            }
        }
    }

    // 2. Dead-pass culling: walk backward from side-effecting root passes.
    std::vector<bool> LivePasses(PassCount, false);
    std::queue<u32> WorkQueue;
    for (u32 PassIndex = 0; PassIndex < PassCount; ++PassIndex) {
        if (Passes[PassIndex].HasSideEffect) {
            LivePasses[PassIndex] = true;
            WorkQueue.push(PassIndex);
        }
    }

    while (!WorkQueue.empty()) {
        const u32 Current = WorkQueue.front();
        WorkQueue.pop();
        for (u32 Producer : ReverseEdges[Current]) {
            if (!LivePasses[Producer]) {
                LivePasses[Producer] = true;
                WorkQueue.push(Producer);
            }
        }
    }

    // 3. Topological sort (Kahn's algorithm) over live passes, breaking ties in declaration order.
    std::vector<u32> InDegree(PassCount, 0);
    u32 LiveCount = 0;
    for (u32 PassIndex = 0; PassIndex < PassCount; ++PassIndex) {
        if (!LivePasses[PassIndex]) {
            Passes[PassIndex].Culled = true;
            ++CulledPassCount;
            continue;
        }
        ++LiveCount;
        for (u32 Producer : ReverseEdges[PassIndex]) {
            if (LivePasses[Producer]) {
                ++InDegree[PassIndex];
            }
        }
    }

    std::priority_queue<u32, std::vector<u32>, std::greater<>> ReadyMinHeap;
    for (u32 PassIndex = 0; PassIndex < PassCount; ++PassIndex) {
        if (LivePasses[PassIndex] && InDegree[PassIndex] == 0) {
            ReadyMinHeap.push(PassIndex);
        }
    }

    ScheduledPassOrder.reserve(LiveCount);
    while (!ReadyMinHeap.empty()) {
        const u32 Current = ReadyMinHeap.top();
        ReadyMinHeap.pop();
        ScheduledPassOrder.push_back(Current);

        for (u32 Dependent : ForwardEdges[Current]) {
            if (!LivePasses[Dependent]) {
                continue;
            }
            if (--InDegree[Dependent] == 0) {
                ReadyMinHeap.push(Dependent);
            }
        }
    }

    if (ScheduledPassOrder.size() != LiveCount) {
        ScheduledPassOrder.clear();
        return false;
    }

    // 4. Synthesize exact Vulkan 1.3 Synchronization2 barriers across scheduled passes
    //    (subresource-aware and deduplicated per pass).
    std::vector<rhi::ResourceState> CurrentTextureSubStates(TotalTextureSubresources);
    for (usize TextureIndex = 0; TextureIndex < Textures.size(); ++TextureIndex) {
        const u32 Start = TextureSubOffsets[TextureIndex];
        const u32 End = TextureSubOffsets[TextureIndex + 1u];
        for (u32 SubIndex = Start; SubIndex < End; ++SubIndex) {
            CurrentTextureSubStates[SubIndex] = Textures[TextureIndex].InitialState;
        }
    }

    std::vector<rhi::ResourceState> CurrentBufferState(Buffers.size());
    for (usize Index = 0; Index < Buffers.size(); ++Index) {
        CurrentBufferState[Index] = Buffers[Index].InitialState;
    }

    auto EmitOrMergeTextureBarrier = [&](PassNode& Pass,
                                         rhi::TextureHandle Handle,
                                         rhi::ResourceState Before,
                                         rhi::ResourceState After,
                                         u32 BaseMip,
                                         u32 MipCount,
                                         u32 BaseLayer,
                                         u32 LayerCount) {
        if (Handle.IsValid()) {
            for (rhi::TextureBarrier& Existing : Pass.SynthesizedTextureBarriers) {
                if (Existing.Texture == Handle && Existing.BaseMipLevel == BaseMip &&
                    Existing.MipLevelCount == MipCount && Existing.BaseArrayLayer == BaseLayer &&
                    Existing.ArrayLayerCount == LayerCount) {
                    if (!IsWriteResourceState(Existing.After) || IsWriteResourceState(After)) {
                        Existing.After = After;
                    }
                    return;
                }
            }
            Pass.SynthesizedTextureBarriers.push_back(
                rhi::TextureBarrier{
                    .Texture = Handle,
                    .Before = Before,
                    .After = After,
                    .BaseMipLevel = BaseMip,
                    .MipLevelCount = MipCount,
                    .BaseArrayLayer = BaseLayer,
                    .ArrayLayerCount = LayerCount,
                }
            );
        }
        ++TotalSynthesizedBarriers;
    };

    auto EmitOrMergeBufferBarrier = [&](PassNode& Pass,
                                        rhi::BufferHandle Handle,
                                        rhi::ResourceState Before,
                                        rhi::ResourceState After) -> rhi::ResourceState {
        if (Handle.IsValid()) {
            for (rhi::BufferBarrier& Existing : Pass.SynthesizedBufferBarriers) {
                if (Existing.Buffer == Handle) {
                    if (IsWriteResourceState(Existing.After) && !IsWriteResourceState(After)) {
                        Existing.ExtraAfter = After;
                        return Existing.After;
                    }
                    if (!IsWriteResourceState(Existing.After) && IsWriteResourceState(After)) {
                        Existing.ExtraAfter = Existing.After;
                        Existing.After = After;
                        return Existing.After;
                    }
                    if (Existing.After != After) {
                        Existing.ExtraAfter = After;
                    }
                    return Existing.After;
                }
            }
            Pass.SynthesizedBufferBarriers.push_back(
                rhi::BufferBarrier{
                    .Buffer = Handle,
                    .Before = Before,
                    .After = After,
                }
            );
        }
        ++TotalSynthesizedBarriers;
        return After;
    };

    for (u32 PassIndex : ScheduledPassOrder) {
        PassNode& Pass = Passes[PassIndex];

        for (const TextureAccess& Access : Pass.TextureAccesses) {
            const u32 TextureIndex = Access.Resource.Index;
            const TextureNode& Node = Textures[TextureIndex];
            const u32 BaseOffset = TextureSubOffsets[TextureIndex];
            const u32 Mips = std::max(1u, Node.MipLevels);
            const u32 Layers = std::max(1u, Node.ArrayLayers);
            const u32 SubCount = Mips * Layers;

            if (Access.UseSubresource && SubCount > 1u) {
                const u32 LocalIndex = Access.MipLevel * Layers + Access.ArrayLayer;
                if (LocalIndex < SubCount) {
                    const rhi::ResourceState PreviousState = CurrentTextureSubStates[BaseOffset + LocalIndex];
                    const bool WriteHazard =
                        Access.IsWrite && IsWriteResourceState(PreviousState) && (PreviousState == Access.State);
                    if (PreviousState != Access.State || WriteHazard) {
                        EmitOrMergeTextureBarrier(
                            Pass,
                            Node.Handle,
                            PreviousState,
                            Access.State,
                            Access.MipLevel,
                            1u,
                            Access.ArrayLayer,
                            1u
                        );
                        CurrentTextureSubStates[BaseOffset + LocalIndex] = Access.State;
                    }
                }
            } else {
                const bool HasPriorPassTextureBarrier = Node.Handle.IsValid() &&
                    std::ranges::any_of(Pass.SynthesizedTextureBarriers, [&](const rhi::TextureBarrier& B) {
                                                            return B.Texture == Node.Handle;
                                                        });
                bool UniformState = !HasPriorPassTextureBarrier;
                const rhi::ResourceState FirstState = CurrentTextureSubStates[BaseOffset];
                for (u32 SubIndex = 1u; SubIndex < SubCount && UniformState; ++SubIndex) {
                    if (CurrentTextureSubStates[BaseOffset + SubIndex] != FirstState) {
                        UniformState = false;
                    }
                }

                if (UniformState) {
                    const bool WriteHazard =
                        Access.IsWrite && IsWriteResourceState(FirstState) && (FirstState == Access.State);
                    if (FirstState != Access.State || WriteHazard) {
                        EmitOrMergeTextureBarrier(
                            Pass,
                            Node.Handle,
                            FirstState,
                            Access.State,
                            0u,
                            0xFFFFFFFFu,
                            0u,
                            0xFFFFFFFFu
                        );
                        for (u32 SubIndex = 0u; SubIndex < SubCount; ++SubIndex) {
                            CurrentTextureSubStates[BaseOffset + SubIndex] = Access.State;
                        }
                    }
                } else {
                    for (u32 Mip = 0u; Mip < Mips; ++Mip) {
                        u32 Layer = 0u;
                        while (Layer < Layers) {
                            const rhi::ResourceState PreviousState =
                                CurrentTextureSubStates[BaseOffset + Mip * Layers + Layer];
                            u32 RunLength = 1u;
                            if (!HasPriorPassTextureBarrier) {
                                while (Layer + RunLength < Layers &&
                                       CurrentTextureSubStates[BaseOffset + Mip * Layers + Layer + RunLength] ==
                                           PreviousState) {
                                    ++RunLength;
                                }
                            }
                            const bool WriteHazard = Access.IsWrite && IsWriteResourceState(PreviousState) &&
                                (PreviousState == Access.State);
                            if (PreviousState != Access.State || WriteHazard) {
                                EmitOrMergeTextureBarrier(
                                    Pass,
                                    Node.Handle,
                                    PreviousState,
                                    Access.State,
                                    Mip,
                                    1u,
                                    Layer,
                                    RunLength
                                );
                            }
                            for (u32 Step = 0u; Step < RunLength; ++Step) {
                                CurrentTextureSubStates[BaseOffset + Mip * Layers + Layer + Step] = Access.State;
                            }
                            Layer += RunLength;
                        }
                    }
                }
            }
        }

        for (const BufferAccess& Access : Pass.BufferAccesses) {
            const u32 BufferIndex = Access.Resource.Index;
            const rhi::ResourceState PreviousState = CurrentBufferState[BufferIndex];
            const bool WriteHazard =
                Access.IsWrite && IsWriteResourceState(PreviousState) && (PreviousState == Access.State);
            if (PreviousState != Access.State || WriteHazard) {
                CurrentBufferState[BufferIndex] =
                    EmitOrMergeBufferBarrier(Pass, Buffers[BufferIndex].Handle, PreviousState, Access.State);
            }
        }
    }

    for (usize TextureIndex = 0; TextureIndex < Textures.size(); ++TextureIndex) {
        const u32 Start = TextureSubOffsets[TextureIndex];
        const u32 End = TextureSubOffsets[TextureIndex + 1u];
        const rhi::ResourceState FirstState = CurrentTextureSubStates[Start];
        bool AllSame = true;
        for (u32 SubIndex = Start + 1u; SubIndex < End; ++SubIndex) {
            if (CurrentTextureSubStates[SubIndex] != FirstState) {
                AllSame = false;
                break;
            }
        }
        Textures[TextureIndex].FinalState = AllSame ? FirstState : rhi::ResourceState::Undefined;
    }

    Compiled = true;
    return true;
}

void RenderGraph::Execute(rhi::CommandList& Command, const rhi::Device& RhiDevice) const {
    PLANA_PROFILE_SCOPE("RenderGraph::Execute");
    PLANA_ASSERT(Compiled, "RenderGraph::Compile() must succeed before Execute()");
    if (!Compiled) {
        return;
    }

    for (u32 PassIndex : ScheduledPassOrder) {
        const PassNode& Pass = Passes[PassIndex];
        Command.BeginGpuTimestampScope(Pass.Name);
        if (!Pass.SynthesizedBufferBarriers.empty() || !Pass.SynthesizedTextureBarriers.empty()) {
            Command.PipelineBarriers(Pass.SynthesizedBufferBarriers, Pass.SynthesizedTextureBarriers);
        }

        const bool HasRenderTargets = !Pass.ColorAttachments.empty() || Pass.HasDepthAttachment;
        if (HasRenderTargets) {
            rhi::RenderingInfo RenderInfo{};
            for (const ColorAttachmentBinding& ColorBind : Pass.ColorAttachments) {
                const rhi::TextureHandle TextureHandle = Textures[ColorBind.Target.Index].Handle;
                if (RenderInfo.RenderAreaWidth == 0) {
                    const rhi::TextureDescription Description = RhiDevice.GetTextureDescription(TextureHandle);
                    RenderInfo.RenderAreaWidth = std::max(1u, Description.Width >> ColorBind.MipLevel);
                    RenderInfo.RenderAreaHeight = std::max(1u, Description.Height >> ColorBind.MipLevel);
                }
                RenderInfo.ColorAttachments.push_back(
                    rhi::RenderAttachment{
                        .Texture = TextureHandle,
                        .LoadClear = ColorBind.LoadClear,
                        .Store = true,
                        .ClearColor = ColorBind.ClearColor,
                        .UseSubresource = ColorBind.UseSubresource,
                        .MipLevel = ColorBind.MipLevel,
                        .ArrayLayer = ColorBind.ArrayLayer,
                    }
                );
            }

            if (Pass.HasDepthAttachment) {
                const rhi::TextureHandle DepthHandle = Textures[Pass.DepthAttachment.Target.Index].Handle;
                if (RenderInfo.RenderAreaWidth == 0) {
                    const rhi::TextureDescription Description = RhiDevice.GetTextureDescription(DepthHandle);
                    RenderInfo.RenderAreaWidth = std::max(1u, Description.Width >> Pass.DepthAttachment.MipLevel);
                    RenderInfo.RenderAreaHeight = std::max(1u, Description.Height >> Pass.DepthAttachment.MipLevel);
                }
                RenderInfo.HasDepthAttachment = true;
                RenderInfo.DepthAttachment = rhi::RenderAttachment{
                    .Texture = DepthHandle,
                    .LoadClear = Pass.DepthAttachment.LoadClear,
                    .Store = true,
                    .ClearDepth = Pass.DepthAttachment.ClearDepth,
                    .UseSubresource = Pass.DepthAttachment.UseSubresource,
                    .MipLevel = Pass.DepthAttachment.MipLevel,
                    .ArrayLayer = Pass.DepthAttachment.ArrayLayer,
                };
            }

            Command.BeginRendering(RenderInfo);
            if (Pass.ExecuteCallback) {
                Pass.ExecuteCallback(Command);
            }
            Command.EndRendering();
        } else if (Pass.ExecuteCallback) {
            Pass.ExecuteCallback(Command);
        }
        Command.EndGpuTimestampScope();
    }
}

std::string_view RenderGraph::GetPassName(u32 PassIndex) const noexcept {
    return PassIndex < Passes.size() ? std::string_view(Passes[PassIndex].Name) : std::string_view{};
}

rhi::ResourceState RenderGraph::GetFinalTextureState(RenderGraphTextureHandle Handle) const noexcept {
    if (!Handle.IsValid() || Handle.Index >= Textures.size()) {
        return rhi::ResourceState::Undefined;
    }
    return Textures[Handle.Index].FinalState;
}

nlohmann::json RenderGraph::Inspect() const {
    nlohmann::json ScheduledJson = nlohmann::json::array();
    for (u32 PassIndex : ScheduledPassOrder) {
        const PassNode& Pass = Passes[PassIndex];
        nlohmann::json BarriersJson = nlohmann::json::array();
        for (const rhi::TextureBarrier& Barrier : Pass.SynthesizedTextureBarriers) {
            BarriersJson.push_back({
                {"kind", "texture"},
                {"before", core::EnumName(Barrier.Before)},
                {"after", core::EnumName(Barrier.After)},
            });
        }
        for (const rhi::BufferBarrier& Barrier : Pass.SynthesizedBufferBarriers) {
            BarriersJson.push_back({
                {"kind", "buffer"},
                {"before", core::EnumName(Barrier.Before)},
                {"after", core::EnumName(Barrier.After)},
            });
        }
        ScheduledJson.push_back({
            {"name", Pass.Name},
            {"barriers", BarriersJson},
        });
    }

    nlohmann::json CulledJson = nlohmann::json::array();
    for (const PassNode& Pass : Passes) {
        if (Pass.Culled) {
            CulledJson.push_back(Pass.Name);
        }
    }

    return nlohmann::json{
        {"subsystem", "plana::render::RenderGraph"},
        {"compiled", Compiled},
        {"declared_passes", Passes.size()},
        {"scheduled_passes", ScheduledJson},
        {"culled_passes", CulledJson},
        {"culled_pass_count", CulledPassCount},
        {"total_synthesized_barriers", TotalSynthesizedBarriers},
    };
}

}  // namespace plana::render
