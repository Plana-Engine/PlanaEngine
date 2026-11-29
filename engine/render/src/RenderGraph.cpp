#include "plana/render/RenderGraph.h"

#include <algorithm>
#include <nlohmann/json.hpp>
#include <queue>

#include "plana/core/Assert.h"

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

void RenderGraph::PassBuilder::WriteColor(RgTextureHandle Target, bool LoadClear,
                                          core::Vec4 ClearColor) {
    PLANA_ASSERT(Target.IsValid() && Target.Index < Graph.Textures.size(),
                 "Invalid RgTextureHandle in WriteColor");
    PassNode& Pass = Graph.Passes[PassIndex];
    Pass.ColorAttachments.push_back(ColorAttachmentBinding{
        .Target = Target,
        .LoadClear = LoadClear,
        .ClearColor = ClearColor,
    });
    Pass.TextureAccesses.push_back(TextureAccess{
        .Resource = Target,
        .State = rhi::ResourceState::ColorAttachment,
        .IsWrite = true,
    });
}

void RenderGraph::PassBuilder::WriteDepth(RgTextureHandle Target, bool LoadClear, f32 ClearDepth) {
    PLANA_ASSERT(Target.IsValid() && Target.Index < Graph.Textures.size(),
                 "Invalid RgTextureHandle in WriteDepth");
    PassNode& Pass = Graph.Passes[PassIndex];
    Pass.HasDepthAttachment = true;
    Pass.DepthAttachment = DepthAttachmentBinding{
        .Target = Target,
        .LoadClear = LoadClear,
        .ClearDepth = ClearDepth,
    };
    Pass.TextureAccesses.push_back(TextureAccess{
        .Resource = Target,
        .State = rhi::ResourceState::DepthAttachmentWrite,
        .IsWrite = true,
    });
}

void RenderGraph::PassBuilder::ReadTexture(RgTextureHandle Texture, rhi::ResourceState ReadState) {
    PLANA_ASSERT(Texture.IsValid() && Texture.Index < Graph.Textures.size(),
                 "Invalid RgTextureHandle in ReadTexture");
    Graph.Passes[PassIndex].TextureAccesses.push_back(TextureAccess{
        .Resource = Texture,
        .State = ReadState,
        .IsWrite = false,
    });
}

void RenderGraph::PassBuilder::WriteTexture(RgTextureHandle Texture,
                                            rhi::ResourceState WriteState) {
    PLANA_ASSERT(Texture.IsValid() && Texture.Index < Graph.Textures.size(),
                 "Invalid RgTextureHandle in WriteTexture");
    Graph.Passes[PassIndex].TextureAccesses.push_back(TextureAccess{
        .Resource = Texture,
        .State = WriteState,
        .IsWrite = true,
    });
}

void RenderGraph::PassBuilder::ReadBuffer(RgBufferHandle Buffer, rhi::ResourceState ReadState) {
    PLANA_ASSERT(Buffer.IsValid() && Buffer.Index < Graph.Buffers.size(),
                 "Invalid RgBufferHandle in ReadBuffer");
    Graph.Passes[PassIndex].BufferAccesses.push_back(BufferAccess{
        .Resource = Buffer,
        .State = ReadState,
        .IsWrite = false,
    });
}

void RenderGraph::PassBuilder::WriteBuffer(RgBufferHandle Buffer, rhi::ResourceState WriteState) {
    PLANA_ASSERT(Buffer.IsValid() && Buffer.Index < Graph.Buffers.size(),
                 "Invalid RgBufferHandle in WriteBuffer");
    Graph.Passes[PassIndex].BufferAccesses.push_back(BufferAccess{
        .Resource = Buffer,
        .State = WriteState,
        .IsWrite = true,
    });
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

RgTextureHandle RenderGraph::ImportTexture(std::string Name, rhi::TextureHandle Handle,
                                           rhi::ResourceState InitialState) {
    Compiled = false;
    const auto Index = static_cast<u32>(Textures.size());
    Textures.push_back(TextureNode{
        .Name = std::move(Name),
        .Handle = Handle,
        .InitialState = InitialState,
    });
    return RgTextureHandle{.Index = Index};
}

RgBufferHandle RenderGraph::ImportBuffer(std::string Name, rhi::BufferHandle Handle,
                                         rhi::ResourceState InitialState) {
    Compiled = false;
    const auto Index = static_cast<u32>(Buffers.size());
    Buffers.push_back(BufferNode{
        .Name = std::move(Name),
        .Handle = Handle,
        .InitialState = InitialState,
    });
    return RgBufferHandle{.Index = Index};
}

void RenderGraph::AddPass(std::string Name, const std::function<void(PassBuilder&)>& SetupFn,
                          RgPassExecuteFn ExecuteFn) {
    Compiled = false;
    const auto PassIndex = static_cast<u32>(Passes.size());
    Passes.push_back(PassNode{
        .Name = std::move(Name),
        .ExecuteCallback = std::move(ExecuteFn),
    });

    if (SetupFn) {
        PassBuilder Builder(PassIndex, *this);
        SetupFn(Builder);
    }
}

bool RenderGraph::Compile() {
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

    std::vector<u32> FirstTextureWriter(Textures.size(), 0xFFFFFFFFu);
    std::vector<u32> FirstBufferWriter(Buffers.size(), 0xFFFFFFFFu);
    for (u32 PassIdx = 0; PassIdx < PassCount; ++PassIdx) {
        for (const TextureAccess& Access : Passes[PassIdx].TextureAccesses) {
            if (Access.IsWrite && FirstTextureWriter[Access.Resource.Index] == 0xFFFFFFFFu) {
                FirstTextureWriter[Access.Resource.Index] = PassIdx;
            }
        }
        for (const BufferAccess& Access : Passes[PassIdx].BufferAccesses) {
            if (Access.IsWrite && FirstBufferWriter[Access.Resource.Index] == 0xFFFFFFFFu) {
                FirstBufferWriter[Access.Resource.Index] = PassIdx;
            }
        }
    }

    std::vector<u32> LastTextureWriter(Textures.size(), 0xFFFFFFFFu);
    std::vector<std::vector<u32>> ActiveTextureReaders(Textures.size());

    std::vector<u32> LastBufferWriter(Buffers.size(), 0xFFFFFFFFu);
    std::vector<std::vector<u32>> ActiveBufferReaders(Buffers.size());

    for (u32 PassIdx = 0; PassIdx < PassCount; ++PassIdx) {
        PassNode& Pass = Passes[PassIdx];
        Pass.SynthesizedTextureBarriers.clear();
        Pass.SynthesizedBufferBarriers.clear();
        Pass.Culled = false;

        for (const TextureAccess& Access : Pass.TextureAccesses) {
            const u32 TexIdx = Access.Resource.Index;
            if (Access.IsWrite) {
                if (LastTextureWriter[TexIdx] != 0xFFFFFFFFu) {
                    AddUniqueEdge(LastTextureWriter[TexIdx], PassIdx);
                }
                for (u32 PrevReader : ActiveTextureReaders[TexIdx]) {
                    AddUniqueEdge(PrevReader, PassIdx);
                }
                ActiveTextureReaders[TexIdx].clear();
                LastTextureWriter[TexIdx] = PassIdx;
            } else {
                if (LastTextureWriter[TexIdx] != 0xFFFFFFFFu) {
                    AddUniqueEdge(LastTextureWriter[TexIdx], PassIdx);
                    ActiveTextureReaders[TexIdx].push_back(PassIdx);
                } else if (Textures[TexIdx].InitialState == rhi::ResourceState::Undefined &&
                           FirstTextureWriter[TexIdx] != 0xFFFFFFFFu) {
                    AddUniqueEdge(FirstTextureWriter[TexIdx], PassIdx);
                } else {
                    ActiveTextureReaders[TexIdx].push_back(PassIdx);
                }
            }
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
                LastBufferWriter[BufIdx] = PassIdx;
            } else {
                if (LastBufferWriter[BufIdx] != 0xFFFFFFFFu) {
                    AddUniqueEdge(LastBufferWriter[BufIdx], PassIdx);
                    ActiveBufferReaders[BufIdx].push_back(PassIdx);
                } else if (Buffers[BufIdx].InitialState == rhi::ResourceState::Undefined &&
                           FirstBufferWriter[BufIdx] != 0xFFFFFFFFu) {
                    AddUniqueEdge(FirstBufferWriter[BufIdx], PassIdx);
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
        // Cycle detected in pass graph.
        ScheduledPassOrder.clear();
        return false;
    }

    // 4. Synthesize exact Vulkan 1.3 Synchronization2 barriers across scheduled passes.
    std::vector<rhi::ResourceState> CurrentTexState(Textures.size());
    for (usize Idx = 0; Idx < Textures.size(); ++Idx) {
        CurrentTexState[Idx] = Textures[Idx].InitialState;
    }

    std::vector<rhi::ResourceState> CurrentBufState(Buffers.size());
    for (usize Idx = 0; Idx < Buffers.size(); ++Idx) {
        CurrentBufState[Idx] = Buffers[Idx].InitialState;
    }

    for (u32 PassIdx : ScheduledPassOrder) {
        PassNode& Pass = Passes[PassIdx];

        for (const TextureAccess& Access : Pass.TextureAccesses) {
            const u32 TexIdx = Access.Resource.Index;
            const rhi::ResourceState PrevState = CurrentTexState[TexIdx];
            const bool WriteHazard =
                Access.IsWrite && IsWriteResourceState(PrevState) && (PrevState == Access.State);
            if (PrevState != Access.State || WriteHazard) {
                if (Textures[TexIdx].Handle.IsValid()) {
                    Pass.SynthesizedTextureBarriers.push_back(rhi::TextureBarrier{
                        .Texture = Textures[TexIdx].Handle,
                        .Before = PrevState,
                        .After = Access.State,
                    });
                }
                ++TotalSynthesizedBarriers;
                CurrentTexState[TexIdx] = Access.State;
            }
        }

        for (const BufferAccess& Access : Pass.BufferAccesses) {
            const u32 BufIdx = Access.Resource.Index;
            const rhi::ResourceState PrevState = CurrentBufState[BufIdx];
            const bool WriteHazard =
                Access.IsWrite && IsWriteResourceState(PrevState) && (PrevState == Access.State);
            if (PrevState != Access.State || WriteHazard) {
                if (Buffers[BufIdx].Handle.IsValid()) {
                    Pass.SynthesizedBufferBarriers.push_back(rhi::BufferBarrier{
                        .Buffer = Buffers[BufIdx].Handle,
                        .Before = PrevState,
                        .After = Access.State,
                    });
                }
                ++TotalSynthesizedBarriers;
                CurrentBufState[BufIdx] = Access.State;
            }
        }
    }

    Compiled = true;
    return true;
}

void RenderGraph::Execute(rhi::CommandList& Cmd, const rhi::Device& RhiDevice) const {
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
                    RenderInfo.RenderAreaWidth = Desc.Width;
                    RenderInfo.RenderAreaHeight = Desc.Height;
                }
                RenderInfo.ColorAttachments.push_back(rhi::RenderAttachment{
                    .Texture = TexHandle,
                    .LoadClear = ColorBind.LoadClear,
                    .Store = true,
                    .ClearColor = ColorBind.ClearColor,
                });
            }

            if (Pass.HasDepthAttachment) {
                const rhi::TextureHandle DepthHandle =
                    Textures[Pass.DepthAttachment.Target.Index].Handle;
                if (RenderInfo.RenderAreaWidth == 0) {
                    const rhi::TextureDesc Desc = RhiDevice.GetTextureDesc(DepthHandle);
                    RenderInfo.RenderAreaWidth = Desc.Width;
                    RenderInfo.RenderAreaHeight = Desc.Height;
                }
                RenderInfo.HasDepthAttachment = true;
                RenderInfo.DepthAttachment = rhi::RenderAttachment{
                    .Texture = DepthHandle,
                    .LoadClear = Pass.DepthAttachment.LoadClear,
                    .Store = true,
                    .ClearDepth = Pass.DepthAttachment.ClearDepth,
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
    return PassIndex < Passes.size() ? std::string_view(Passes[PassIndex].Name)
                                     : std::string_view{};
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
