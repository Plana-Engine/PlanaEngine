#include "plana/render/RenderGraph.h"

#include <algorithm>
#include <nlohmann/json.hpp>
#include <queue>

#include "plana/core/Assert.h"
#include "plana/core/Profiler.h"

namespace plana::render {

namespace {

constexpr bool IsWriteResourceState(rhi::ResourceState State) noexcept {
    switch (State) {
        case rhi::ResourceState::TransferDst:
        case rhi::ResourceState::StorageReadWrite:
        case rhi::ResourceState::ColorAttachment:
        case rhi::ResourceState::DepthAttachmentWrite:
            return true;
        default:
            return false;
    }
}

}  // namespace

void RenderGraph::PassBuilder::WriteColor(RgTextureHandle Target, bool LoadClear, core::Vec4 ClearColor) {
    PLANA_ASSERT(Target.IsValid() && Target.Index < Graph.Textures.size(), "Invalid RgTextureHandle in WriteColor");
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
    RgTextureHandle Target,
    u32 MipLevel,
    u32 ArrayLayer,
    bool LoadClear,
    core::Vec4 ClearColor
) {
    PLANA_ASSERT(
        Target.IsValid() && Target.Index < Graph.Textures.size(),
        "Invalid RgTextureHandle in WriteColorSubresource"
    );
    TextureNode& TexNode = Graph.Textures[Target.Index];
    TexNode.MipLevels = std::max(TexNode.MipLevels, MipLevel + 1u);
    TexNode.ArrayLayers = std::max(TexNode.ArrayLayers, ArrayLayer + 1u);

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

void RenderGraph::PassBuilder::WriteDepth(RgTextureHandle Target, bool LoadClear, f32 ClearDepth) {
    PLANA_ASSERT(Target.IsValid() && Target.Index < Graph.Textures.size(), "Invalid RgTextureHandle in WriteDepth");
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
    RgTextureHandle Target,
    u32 MipLevel,
    u32 ArrayLayer,
    bool LoadClear,
    f32 ClearDepth
) {
    PLANA_ASSERT(
        Target.IsValid() && Target.Index < Graph.Textures.size(),
        "Invalid RgTextureHandle in WriteDepthSubresource"
    );
    TextureNode& TexNode = Graph.Textures[Target.Index];
    TexNode.MipLevels = std::max(TexNode.MipLevels, MipLevel + 1u);
    TexNode.ArrayLayers = std::max(TexNode.ArrayLayers, ArrayLayer + 1u);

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

void RenderGraph::PassBuilder::ReadTexture(RgTextureHandle Texture, rhi::ResourceState ReadState) {
    PLANA_ASSERT(Texture.IsValid() && Texture.Index < Graph.Textures.size(), "Invalid RgTextureHandle in ReadTexture");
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

void RenderGraph::PassBuilder::WriteTexture(RgTextureHandle Texture, rhi::ResourceState WriteState) {
    PLANA_ASSERT(Texture.IsValid() && Texture.Index < Graph.Textures.size(), "Invalid RgTextureHandle in WriteTexture");
    Graph.Passes[PassIndex].TextureAccesses.push_back(
        TextureAccess{
            .Resource = Texture,
            .State = WriteState,
            .IsWrite = true,
        }
    );
}

void RenderGraph::PassBuilder::ReadBuffer(RgBufferHandle Buffer, rhi::ResourceState ReadState) {
    PLANA_ASSERT(Buffer.IsValid() && Buffer.Index < Graph.Buffers.size(), "Invalid RgBufferHandle in ReadBuffer");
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

void RenderGraph::PassBuilder::WriteBuffer(RgBufferHandle Buffer, rhi::ResourceState WriteState) {
    PLANA_ASSERT(Buffer.IsValid() && Buffer.Index < Graph.Buffers.size(), "Invalid RgBufferHandle in WriteBuffer");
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

RgTextureHandle RenderGraph::ImportTexture(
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
    return RgTextureHandle{.Index = Index};
}

RgBufferHandle RenderGraph::ImportBuffer(std::string Name, rhi::BufferHandle Handle, rhi::ResourceState InitialState) {
    Compiled = false;
    const auto Index = static_cast<u32>(Buffers.size());
    Buffers.push_back(
        BufferNode{
            .Name = std::move(Name),
            .Handle = Handle,
            .InitialState = InitialState,
        }
    );
    return RgBufferHandle{.Index = Index};
}

void RenderGraph::AddPass(
    std::string Name,
    const std::function<void(PassBuilder&)>& SetupFn,
    RgPassExecuteFn ExecuteFn
) {
    Compiled = false;
    const auto PassIndex = static_cast<u32>(Passes.size());
    Passes.push_back(
        PassNode{
            .Name = std::move(Name),
            .ExecuteCallback = std::move(ExecuteFn),
        }
    );

    if (SetupFn) {
        PassBuilder Builder(PassIndex, *this);
        SetupFn(Builder);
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
    std::vector<u32> TexSubOffsets(Textures.size() + 1u, 0u);
    for (usize TexIdx = 0; TexIdx < Textures.size(); ++TexIdx) {
        const u32 SubCount = std::max(1u, Textures[TexIdx].MipLevels) * std::max(1u, Textures[TexIdx].ArrayLayers);
        TexSubOffsets[TexIdx + 1u] = TexSubOffsets[TexIdx] + SubCount;
    }
    const u32 TotalTexSubresources = TexSubOffsets.back();

    auto ForEachTexSubresource = [&](const TextureAccess& Access, auto&& Fn) {
        const u32 TexIdx = Access.Resource.Index;
        const TextureNode& Node = Textures[TexIdx];
        const u32 BaseOff = TexSubOffsets[TexIdx];
        const u32 Layers = std::max(1u, Node.ArrayLayers);
        const u32 SubCount = std::max(1u, Node.MipLevels) * Layers;
        if (Access.UseSubresource) {
            const u32 LocalIdx = Access.MipLevel * Layers + Access.ArrayLayer;
            if (LocalIdx < SubCount) {
                Fn(BaseOff + LocalIdx);
            }
        } else {
            for (u32 LocalIdx = 0; LocalIdx < SubCount; ++LocalIdx) {
                Fn(BaseOff + LocalIdx);
            }
        }
    };

    std::vector<u32> FirstTextureWriter(TotalTexSubresources, 0xFFFFFFFFu);
    std::vector<u32> FirstBufferWriter(Buffers.size(), 0xFFFFFFFFu);
    for (u32 PassIdx = 0; PassIdx < PassCount; ++PassIdx) {
        for (const TextureAccess& Access : Passes[PassIdx].TextureAccesses) {
            if (Access.IsWrite) {
                ForEachTexSubresource(Access, [&](u32 SubGlobalIdx) {
                    if (FirstTextureWriter[SubGlobalIdx] == 0xFFFFFFFFu) {
                        FirstTextureWriter[SubGlobalIdx] = PassIdx;
                    }
                });
            }
        }
        for (const BufferAccess& Access : Passes[PassIdx].BufferAccesses) {
            if (Access.IsWrite && FirstBufferWriter[Access.Resource.Index] == 0xFFFFFFFFu) {
                FirstBufferWriter[Access.Resource.Index] = PassIdx;
            }
        }
    }

    std::vector<u32> LastTextureWriter(TotalTexSubresources, 0xFFFFFFFFu);
    std::vector<std::vector<u32>> ActiveTextureReaders(TotalTexSubresources);
    std::vector<std::vector<u32>> DeferredFirstWriteTexReaders(TotalTexSubresources);

    std::vector<u32> LastBufferWriter(Buffers.size(), 0xFFFFFFFFu);
    std::vector<std::vector<u32>> ActiveBufferReaders(Buffers.size());
    std::vector<std::vector<u32>> DeferredFirstWriteBufReaders(Buffers.size());

    for (u32 PassIdx = 0; PassIdx < PassCount; ++PassIdx) {
        PassNode& Pass = Passes[PassIdx];
        Pass.SynthesizedTextureBarriers.clear();
        Pass.SynthesizedBufferBarriers.clear();
        Pass.Culled = false;

        for (const TextureAccess& Access : Pass.TextureAccesses) {
            const u32 TexIdx = Access.Resource.Index;
            ForEachTexSubresource(Access, [&](u32 SubGlobalIdx) {
                if (Access.IsWrite) {
                    if (LastTextureWriter[SubGlobalIdx] != 0xFFFFFFFFu) {
                        AddUniqueEdge(LastTextureWriter[SubGlobalIdx], PassIdx);
                    }
                    for (u32 PrevReader : ActiveTextureReaders[SubGlobalIdx]) {
                        AddUniqueEdge(PrevReader, PassIdx);
                    }
                    ActiveTextureReaders[SubGlobalIdx].clear();
                    if (PassIdx == FirstTextureWriter[SubGlobalIdx] &&
                        !DeferredFirstWriteTexReaders[SubGlobalIdx].empty()) {
                        ActiveTextureReaders[SubGlobalIdx] = std::move(DeferredFirstWriteTexReaders[SubGlobalIdx]);
                        DeferredFirstWriteTexReaders[SubGlobalIdx].clear();
                    }
                    LastTextureWriter[SubGlobalIdx] = PassIdx;
                } else {
                    if (LastTextureWriter[SubGlobalIdx] != 0xFFFFFFFFu) {
                        AddUniqueEdge(LastTextureWriter[SubGlobalIdx], PassIdx);
                        ActiveTextureReaders[SubGlobalIdx].push_back(PassIdx);
                    } else if (
                        Textures[TexIdx].InitialState == rhi::ResourceState::Undefined &&
                        FirstTextureWriter[SubGlobalIdx] != 0xFFFFFFFFu
                    ) {
                        AddUniqueEdge(FirstTextureWriter[SubGlobalIdx], PassIdx);
                        DeferredFirstWriteTexReaders[SubGlobalIdx].push_back(PassIdx);
                    } else {
                        ActiveTextureReaders[SubGlobalIdx].push_back(PassIdx);
                    }
                }
            });
        }

        for (const BufferAccess& Access : Pass.BufferAccesses) {
            const u32 BufIdx = Access.Resource.Index;
            if (Access.IsWrite) {
                if (LastBufferWriter[BufIdx] != 0xFFFFFFFFu) {
                    AddUniqueEdge(LastBufferWriter[BufIdx], PassIdx);
                }
                for (u32 PrevReader : ActiveBufferReaders[BufIdx]) {
                    AddUniqueEdge(PrevReader, PassIdx);
                }
                ActiveBufferReaders[BufIdx].clear();
                if (PassIdx == FirstBufferWriter[BufIdx] && !DeferredFirstWriteBufReaders[BufIdx].empty()) {
                    ActiveBufferReaders[BufIdx] = std::move(DeferredFirstWriteBufReaders[BufIdx]);
                    DeferredFirstWriteBufReaders[BufIdx].clear();
                }
                LastBufferWriter[BufIdx] = PassIdx;
            } else {
                if (LastBufferWriter[BufIdx] != 0xFFFFFFFFu) {
                    AddUniqueEdge(LastBufferWriter[BufIdx], PassIdx);
                    ActiveBufferReaders[BufIdx].push_back(PassIdx);
                } else if (
                    Buffers[BufIdx].InitialState == rhi::ResourceState::Undefined &&
                    FirstBufferWriter[BufIdx] != 0xFFFFFFFFu
                ) {
                    AddUniqueEdge(FirstBufferWriter[BufIdx], PassIdx);
                    DeferredFirstWriteBufReaders[BufIdx].push_back(PassIdx);
                } else {
                    ActiveBufferReaders[BufIdx].push_back(PassIdx);
                }
            }
        }
    }

    // 2. Dead-pass culling: walk backward from side-effecting root passes.
    std::vector<bool> LivePasses(PassCount, false);
    std::queue<u32> WorkQueue;
    for (u32 PassIdx = 0; PassIdx < PassCount; ++PassIdx) {
        if (Passes[PassIdx].HasSideEffect) {
            LivePasses[PassIdx] = true;
            WorkQueue.push(PassIdx);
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
    for (u32 PassIdx = 0; PassIdx < PassCount; ++PassIdx) {
        if (!LivePasses[PassIdx]) {
            Passes[PassIdx].Culled = true;
            ++CulledPassCount;
            continue;
        }
        ++LiveCount;
        for (u32 Producer : ReverseEdges[PassIdx]) {
            if (LivePasses[Producer]) {
                ++InDegree[PassIdx];
            }
        }
    }

    std::priority_queue<u32, std::vector<u32>, std::greater<>> ReadyMinHeap;
    for (u32 PassIdx = 0; PassIdx < PassCount; ++PassIdx) {
        if (LivePasses[PassIdx] && InDegree[PassIdx] == 0) {
            ReadyMinHeap.push(PassIdx);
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
    std::vector<rhi::ResourceState> CurrentTexSubStates(TotalTexSubresources);
    for (usize TexIdx = 0; TexIdx < Textures.size(); ++TexIdx) {
        const u32 Start = TexSubOffsets[TexIdx];
        const u32 End = TexSubOffsets[TexIdx + 1u];
        for (u32 SubIdx = Start; SubIdx < End; ++SubIdx) {
            CurrentTexSubStates[SubIdx] = Textures[TexIdx].InitialState;
        }
    }

    std::vector<rhi::ResourceState> CurrentBufState(Buffers.size());
    for (usize Idx = 0; Idx < Buffers.size(); ++Idx) {
        CurrentBufState[Idx] = Buffers[Idx].InitialState;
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

    for (u32 PassIdx : ScheduledPassOrder) {
        PassNode& Pass = Passes[PassIdx];

        for (const TextureAccess& Access : Pass.TextureAccesses) {
            const u32 TexIdx = Access.Resource.Index;
            const TextureNode& Node = Textures[TexIdx];
            const u32 BaseOff = TexSubOffsets[TexIdx];
            const u32 Mips = std::max(1u, Node.MipLevels);
            const u32 Layers = std::max(1u, Node.ArrayLayers);
            const u32 SubCount = Mips * Layers;

            if (Access.UseSubresource && SubCount > 1u) {
                const u32 LocalIdx = Access.MipLevel * Layers + Access.ArrayLayer;
                if (LocalIdx < SubCount) {
                    const rhi::ResourceState PrevState = CurrentTexSubStates[BaseOff + LocalIdx];
                    const bool WriteHazard =
                        Access.IsWrite && IsWriteResourceState(PrevState) && (PrevState == Access.State);
                    if (PrevState != Access.State || WriteHazard) {
                        EmitOrMergeTextureBarrier(
                            Pass,
                            Node.Handle,
                            PrevState,
                            Access.State,
                            Access.MipLevel,
                            1u,
                            Access.ArrayLayer,
                            1u
                        );
                        CurrentTexSubStates[BaseOff + LocalIdx] = Access.State;
                    }
                }
            } else {
                const bool HasPriorPassTexBarrier = Node.Handle.IsValid() &&
                    std::ranges::any_of(Pass.SynthesizedTextureBarriers, [&](const rhi::TextureBarrier& B) {
                                                        return B.Texture == Node.Handle;
                                                    });
                bool UniformState = !HasPriorPassTexBarrier;
                const rhi::ResourceState FirstState = CurrentTexSubStates[BaseOff];
                for (u32 SubIdx = 1u; SubIdx < SubCount && UniformState; ++SubIdx) {
                    if (CurrentTexSubStates[BaseOff + SubIdx] != FirstState) {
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
                        for (u32 SubIdx = 0u; SubIdx < SubCount; ++SubIdx) {
                            CurrentTexSubStates[BaseOff + SubIdx] = Access.State;
                        }
                    }
                } else {
                    for (u32 Mip = 0u; Mip < Mips; ++Mip) {
                        u32 Layer = 0u;
                        while (Layer < Layers) {
                            const rhi::ResourceState PrevState = CurrentTexSubStates[BaseOff + Mip * Layers + Layer];
                            u32 RunLen = 1u;
                            if (!HasPriorPassTexBarrier) {
                                while (Layer + RunLen < Layers &&
                                       CurrentTexSubStates[BaseOff + Mip * Layers + Layer + RunLen] == PrevState) {
                                    ++RunLen;
                                }
                            }
                            const bool WriteHazard =
                                Access.IsWrite && IsWriteResourceState(PrevState) && (PrevState == Access.State);
                            if (PrevState != Access.State || WriteHazard) {
                                EmitOrMergeTextureBarrier(
                                    Pass,
                                    Node.Handle,
                                    PrevState,
                                    Access.State,
                                    Mip,
                                    1u,
                                    Layer,
                                    RunLen
                                );
                            }
                            for (u32 Step = 0u; Step < RunLen; ++Step) {
                                CurrentTexSubStates[BaseOff + Mip * Layers + Layer + Step] = Access.State;
                            }
                            Layer += RunLen;
                        }
                    }
                }
            }
        }

        for (const BufferAccess& Access : Pass.BufferAccesses) {
            const u32 BufIdx = Access.Resource.Index;
            const rhi::ResourceState PrevState = CurrentBufState[BufIdx];
            const bool WriteHazard = Access.IsWrite && IsWriteResourceState(PrevState) && (PrevState == Access.State);
            if (PrevState != Access.State || WriteHazard) {
                CurrentBufState[BufIdx] =
                    EmitOrMergeBufferBarrier(Pass, Buffers[BufIdx].Handle, PrevState, Access.State);
            }
        }
    }

    for (usize TexIdx = 0; TexIdx < Textures.size(); ++TexIdx) {
        const u32 Start = TexSubOffsets[TexIdx];
        const u32 End = TexSubOffsets[TexIdx + 1u];
        const rhi::ResourceState FirstState = CurrentTexSubStates[Start];
        bool AllSame = true;
        for (u32 SubIdx = Start + 1u; SubIdx < End; ++SubIdx) {
            if (CurrentTexSubStates[SubIdx] != FirstState) {
                AllSame = false;
                break;
            }
        }
        Textures[TexIdx].FinalState = AllSame ? FirstState : rhi::ResourceState::Undefined;
    }

    Compiled = true;
    return true;
}

void RenderGraph::Execute(rhi::CommandList& Cmd, const rhi::Device& RhiDevice) const {
    PLANA_PROFILE_SCOPE("RenderGraph::Execute");
    PLANA_ASSERT(Compiled, "RenderGraph::Compile() must succeed before Execute()");
    if (!Compiled) {
        return;
    }

    for (u32 PassIdx : ScheduledPassOrder) {
        const PassNode& Pass = Passes[PassIdx];
        Cmd.BeginGpuTimestampScope(Pass.Name);
        if (!Pass.SynthesizedBufferBarriers.empty() || !Pass.SynthesizedTextureBarriers.empty()) {
            Cmd.PipelineBarriers(Pass.SynthesizedBufferBarriers, Pass.SynthesizedTextureBarriers);
        }

        const bool HasRenderTargets = !Pass.ColorAttachments.empty() || Pass.HasDepthAttachment;
        if (HasRenderTargets) {
            rhi::RenderingInfo RenderInfo{};
            for (const ColorAttachmentBinding& ColorBind : Pass.ColorAttachments) {
                const rhi::TextureHandle TexHandle = Textures[ColorBind.Target.Index].Handle;
                if (RenderInfo.RenderAreaWidth == 0) {
                    const rhi::TextureDesc Desc = RhiDevice.GetTextureDesc(TexHandle);
                    RenderInfo.RenderAreaWidth = std::max(1u, Desc.Width >> ColorBind.MipLevel);
                    RenderInfo.RenderAreaHeight = std::max(1u, Desc.Height >> ColorBind.MipLevel);
                }
                RenderInfo.ColorAttachments.push_back(
                    rhi::RenderAttachment{
                        .Texture = TexHandle,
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
                    const rhi::TextureDesc Desc = RhiDevice.GetTextureDesc(DepthHandle);
                    RenderInfo.RenderAreaWidth = std::max(1u, Desc.Width >> Pass.DepthAttachment.MipLevel);
                    RenderInfo.RenderAreaHeight = std::max(1u, Desc.Height >> Pass.DepthAttachment.MipLevel);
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

            Cmd.BeginRendering(RenderInfo);
            if (Pass.ExecuteCallback) {
                Pass.ExecuteCallback(Cmd);
            }
            Cmd.EndRendering();
        } else if (Pass.ExecuteCallback) {
            Pass.ExecuteCallback(Cmd);
        }
        Cmd.EndGpuTimestampScope();
    }
}

std::string_view RenderGraph::GetPassName(u32 PassIndex) const noexcept {
    return PassIndex < Passes.size() ? std::string_view(Passes[PassIndex].Name) : std::string_view{};
}

rhi::ResourceState RenderGraph::GetFinalTextureState(RgTextureHandle Handle) const noexcept {
    if (!Handle.IsValid() || Handle.Index >= Textures.size()) {
        return rhi::ResourceState::Undefined;
    }
    return Textures[Handle.Index].FinalState;
}

nlohmann::json RenderGraph::Inspect() const {
    nlohmann::json ScheduledJson = nlohmann::json::array();
    for (u32 PassIdx : ScheduledPassOrder) {
        const PassNode& Pass = Passes[PassIdx];
        nlohmann::json BarriersJson = nlohmann::json::array();
        for (const rhi::TextureBarrier& Barrier : Pass.SynthesizedTextureBarriers) {
            BarriersJson.push_back({
                {"kind", "texture"},
                {"before", rhi::ResourceStateToString(Barrier.Before)},
                {"after", rhi::ResourceStateToString(Barrier.After)},
            });
        }
        for (const rhi::BufferBarrier& Barrier : Pass.SynthesizedBufferBarriers) {
            BarriersJson.push_back({
                {"kind", "buffer"},
                {"before", rhi::ResourceStateToString(Barrier.Before)},
                {"after", rhi::ResourceStateToString(Barrier.After)},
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
