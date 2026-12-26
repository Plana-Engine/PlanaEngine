#include "plana/render/RenderGraph.h"

#include <algorithm>
#include <queue>

#include "plana/core/Assert.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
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

bool GraphTexture::Create(
    rhi::Device& RhiDevice,
    const rhi::TextureDescription& Description,
    rhi::SamplerHandle Sampler
) {
    const bool KeepsShaderIndex = Dimension == rhi::TextureDimension::Texture2D && Description.Dimension == Dimension;
    if (!KeepsShaderIndex) {
        ReleaseShaderIndex(RhiDevice);
    } else if (ShaderIndex != rhi::Device::InvalidBindlessIndex) {
        RhiDevice.WaitIdle();
    }
    if (Handle.IsValid()) {
        RhiDevice.DestroyTexture(Handle);
    }
    Handle = RhiDevice.CreateTexture(Description);
    State = rhi::ResourceState::Undefined;
    Dimension = Description.Dimension;
    MipLevels = std::max(1u, Description.MipLevels);
    ArrayLayers = std::max(1u, Description.ArrayLayers);
    if (!Handle.IsValid()) {
        ReleaseShaderIndex(RhiDevice);
        return false;
    }
    if ((Description.Usage & rhi::TextureUsage::Sampled) != rhi::TextureUsage::Sampled) {
        return true;
    }
    switch (Dimension) {
        case rhi::TextureDimension::TextureCube:
            ShaderIndex = RhiDevice.RegisterBindlessCubemap(Handle, Sampler);
            break;
        case rhi::TextureDimension::Texture2DArray:
            ShaderIndex = RhiDevice.RegisterBindlessShadowArray(Handle, Sampler);
            break;
        case rhi::TextureDimension::Texture3D:
            PLANA_ASSERT(false, "the render graph holds no 3D texture");
            break;
        case rhi::TextureDimension::Texture2D:
            if (ShaderIndex != rhi::Device::InvalidBindlessIndex) {
                RhiDevice.UpdateBindlessTexture(ShaderIndex, Handle, Sampler);
            } else {
                ShaderIndex = RhiDevice.RegisterBindlessTexture(Handle, Sampler);
            }
            break;
    }
    return ShaderIndex != rhi::Device::InvalidBindlessIndex;
}

void GraphTexture::Destroy(rhi::Device& RhiDevice) {
    ReleaseShaderIndex(RhiDevice);
    if (Handle.IsValid()) {
        RhiDevice.DestroyTexture(Handle);
    }
    *this = GraphTexture{};
}

void GraphTexture::ReleaseShaderIndex(rhi::Device& RhiDevice) {
    if (ShaderIndex == rhi::Device::InvalidBindlessIndex) {
        return;
    }
    switch (Dimension) {
        case rhi::TextureDimension::TextureCube:
            RhiDevice.UnregisterBindlessCubemap(ShaderIndex);
            break;
        case rhi::TextureDimension::Texture2DArray:
            RhiDevice.UnregisterBindlessShadowArray(ShaderIndex);
            break;
        case rhi::TextureDimension::Texture3D:
        case rhi::TextureDimension::Texture2D:
            RhiDevice.UnregisterBindlessTexture(ShaderIndex);
            break;
    }
    ShaderIndex = rhi::Device::InvalidBindlessIndex;
}

bool GraphBuffer::Create(rhi::Device& RhiDevice, const rhi::BufferDescription& Description) {
    Destroy(RhiDevice);
    Handle = RhiDevice.CreateBuffer(Description);
    if (!Handle.IsValid()) {
        return false;
    }
    Size = Description.SizeBytes;
    UploadedState = rhi::StateAfterUpload(Description.Usage);
    if (rhi::HasBufferUsage(Description.Usage, rhi::BufferUsage::Storage)) {
        ShaderIndex = RhiDevice.RegisterBindlessStorageBuffer(Handle);
        return ShaderIndex != rhi::Device::InvalidBindlessIndex;
    }
    return true;
}

bool GraphBuffer::Grow(rhi::Device& RhiDevice, const rhi::BufferDescription& Description, u64 KeptBytes) {
    GraphBuffer Grown;
    if (!Grown.Create(RhiDevice, Description)) {
        Grown.Destroy(RhiDevice);
        return false;
    }
    if (KeptBytes > 0u) {
        const bool Copied = RhiDevice.RecordBeforeFrame([&](rhi::CommandList& Command) {
            Command.BufferTransition(Handle, State, rhi::ResourceState::TransferSource);
            Command.CopyBuffer(Handle, Grown.Handle, KeptBytes, 0, 0);
            Command.BufferTransition(Grown.Handle, rhi::ResourceState::TransferDestination, Grown.UploadedState);
        });
        if (!Copied) {
            Grown.Destroy(RhiDevice);
            return false;
        }
        Grown.State = Grown.UploadedState;
    }
    Destroy(RhiDevice);
    *this = std::move(Grown);
    return true;
}

bool GraphBuffer::Upload(rhi::Device& RhiDevice, const void* Data, usize SizeBytes, usize OffsetBytes) {
    if (!RhiDevice.UploadBufferBeforeFrame(Handle, Data, SizeBytes, OffsetBytes)) {
        return false;
    }
    State = UploadedState;
    return true;
}

void GraphBuffer::Destroy(rhi::Device& RhiDevice) {
    if (ShaderIndex != rhi::Device::InvalidBindlessIndex) {
        RhiDevice.UnregisterBindlessStorageBuffer(ShaderIndex);
    }
    if (Handle.IsValid()) {
        RhiDevice.DestroyBuffer(Handle);
    }
    *this = GraphBuffer{};
}

void RenderGraph::PassBuilder::WriteClearedColor(GraphTexture& Target, core::Vec4 ClearColor) {
    AddColorAttachment(Target, ColorAttachmentBinding{.ClearOnLoad = true, .ClearColor = ClearColor});
}

void RenderGraph::PassBuilder::WriteOverColor(GraphTexture& Target) {
    AddColorAttachment(Target, ColorAttachmentBinding{.ClearOnLoad = false});
}

void RenderGraph::PassBuilder::WriteOverColorSubresource(GraphTexture& Target, u32 MipLevel, u32 ArrayLayer) {
    AddColorAttachment(
        Target,
        ColorAttachmentBinding{
            .ClearOnLoad = false,
            .UseSubresource = true,
            .MipLevel = MipLevel,
            .ArrayLayer = ArrayLayer,
        }
    );
}

void RenderGraph::PassBuilder::WriteClearedDepth(GraphTexture& Target) {
    AddDepthAttachment(Target, DepthAttachmentBinding{.ClearOnLoad = true});
}

void RenderGraph::PassBuilder::WriteOverDepth(GraphTexture& Target) {
    AddDepthAttachment(Target, DepthAttachmentBinding{.ClearOnLoad = false});
}

void RenderGraph::PassBuilder::WriteClearedDepthSubresource(GraphTexture& Target, u32 MipLevel, u32 ArrayLayer) {
    AddDepthAttachment(
        Target,
        DepthAttachmentBinding{
            .ClearOnLoad = true,
            .UseSubresource = true,
            .MipLevel = MipLevel,
            .ArrayLayer = ArrayLayer,
        }
    );
}

void RenderGraph::PassBuilder::AddColorAttachment(GraphTexture& Target, const ColorAttachmentBinding& Binding) {
    Graph.Passes[PassIndex].ColorAttachments.push_back(Binding);
    Graph.Passes[PassIndex].ColorAttachments.back().Target = Target.Handle;
    AddAttachmentAccess(
        Target,
        TextureAccess{
            .Texture = Graph.FindOrAddTexture(Target),
            .State = rhi::ResourceState::ColorAttachment,
            .IsWrite = true,
            .UseSubresource = Binding.UseSubresource,
            .MipLevel = Binding.MipLevel,
            .ArrayLayer = Binding.ArrayLayer,
        }
    );
}

void RenderGraph::PassBuilder::AddDepthAttachment(GraphTexture& Target, const DepthAttachmentBinding& Binding) {
    PassNode& Pass = Graph.Passes[PassIndex];
    Pass.HasDepthAttachment = true;
    Pass.DepthAttachment = Binding;
    Pass.DepthAttachment.Target = Target.Handle;
    AddAttachmentAccess(
        Target,
        TextureAccess{
            .Texture = Graph.FindOrAddTexture(Target),
            .State = rhi::ResourceState::DepthAttachmentWrite,
            .IsWrite = true,
            .UseSubresource = Binding.UseSubresource,
            .MipLevel = Binding.MipLevel,
            .ArrayLayer = Binding.ArrayLayer,
        }
    );
}

void RenderGraph::PassBuilder::AddAttachmentAccess(const GraphTexture& Target, const TextureAccess& Access) {
    PLANA_ASSERT(
        Access.MipLevel < Target.MipLevels && Access.ArrayLayer < Target.ArrayLayers,
        "the texture has no such mip level or array layer"
    );
    Graph.Passes[PassIndex].TextureAccesses.push_back(Access);
}

u32 RenderGraph::PassBuilder::ReadTexture(GraphTexture& Texture, rhi::ResourceState ReadState) {
    const u32 TextureIndex = Graph.FindOrAddTexture(Texture);
    auto& Accesses = Graph.Passes[PassIndex].TextureAccesses;
    const bool Duplicate = std::ranges::any_of(Accesses, [&](const TextureAccess& Existing) {
        return Existing.Texture == TextureIndex && Existing.State == ReadState && !Existing.IsWrite;
    });
    if (!Duplicate) {
        Accesses.push_back(
            TextureAccess{
                .Texture = TextureIndex,
                .State = ReadState,
                .IsWrite = false,
            }
        );
    }
    return Texture.ShaderIndex;
}

u32 RenderGraph::PassBuilder::ReadBuffer(GraphBuffer& Buffer, rhi::ResourceState ReadState) {
    const u32 BufferIndex = Graph.FindOrAddBuffer(Buffer);
    auto& Accesses = Graph.Passes[PassIndex].BufferAccesses;
    const bool Duplicate = std::ranges::any_of(Accesses, [&](const BufferAccess& Existing) {
        return Existing.Buffer == BufferIndex && Existing.State == ReadState && !Existing.IsWrite;
    });
    if (!Duplicate) {
        Accesses.push_back(
            BufferAccess{
                .Buffer = BufferIndex,
                .State = ReadState,
                .IsWrite = false,
            }
        );
    }
    return Buffer.ShaderIndex;
}

u32 RenderGraph::PassBuilder::WriteBuffer(GraphBuffer& Buffer, rhi::ResourceState WriteState) {
    Graph.Passes[PassIndex].BufferAccesses.push_back(
        BufferAccess{
            .Buffer = Graph.FindOrAddBuffer(Buffer),
            .State = WriteState,
            .IsWrite = true,
        }
    );
    return Buffer.ShaderIndex;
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

u32 RenderGraph::FindOrAddTexture(GraphTexture& Texture) {
    PLANA_ASSERT(Texture.IsValid(), "a pass uses a texture that was not created");
    const auto Found = std::ranges::find(Textures, &Texture);
    const auto Index = static_cast<u32>(Found - Textures.begin());
    if (Found == Textures.end()) {
        Textures.push_back(&Texture);
    }
    return Index;
}

u32 RenderGraph::FindOrAddBuffer(GraphBuffer& Buffer) {
    PLANA_ASSERT(Buffer.IsValid(), "a pass uses a buffer that was not created");
    const auto Found = std::ranges::find(Buffers, &Buffer);
    const auto Index = static_cast<u32>(Found - Buffers.begin());
    if (Found == Buffers.end()) {
        Buffers.push_back(&Buffer);
    }
    return Index;
}

u32 RenderGraph::BeginPass(std::string Name) {
    Compiled = false;
    Passes.push_back(PassNode{.Name = std::move(Name)});
    return static_cast<u32>(Passes.size() - 1u);
}

namespace {

constexpr u32 NoPass = 0xFFFFFFFFu;

bool NeedsBarrier(rhi::ResourceState Previous, rhi::ResourceState Next, bool IsWrite) noexcept {
    const bool WriteHazard = IsWrite && IsWriteResourceState(Previous) && (Previous == Next);
    return Previous != Next || WriteHazard;
}

class ResourceHazardTracker {
public:
    explicit ResourceHazardTracker(usize SlotCount)
        : FirstWriter(SlotCount, NoPass)
        , LastWriter(SlotCount, NoPass)
        , ActiveReaders(SlotCount)
        , DeferredFirstWriteReaders(SlotCount) {}

    void NoteWriter(u32 Slot, u32 PassIndex) {
        if (FirstWriter[Slot] == NoPass) {
            FirstWriter[Slot] = PassIndex;
        }
    }

    template <typename AddEdgeFunction>
    void Write(u32 Slot, u32 PassIndex, AddEdgeFunction&& AddEdge) {
        if (LastWriter[Slot] != NoPass) {
            AddEdge(LastWriter[Slot], PassIndex);
        }
        for (u32 PreviousReader : ActiveReaders[Slot]) {
            AddEdge(PreviousReader, PassIndex);
        }
        ActiveReaders[Slot].clear();
        if (PassIndex == FirstWriter[Slot] && !DeferredFirstWriteReaders[Slot].empty()) {
            ActiveReaders[Slot] = std::move(DeferredFirstWriteReaders[Slot]);
            DeferredFirstWriteReaders[Slot].clear();
        }
        LastWriter[Slot] = PassIndex;
    }

    template <typename AddEdgeFunction>
    void Read(u32 Slot, u32 PassIndex, bool StartsUndefined, AddEdgeFunction&& AddEdge) {
        if (LastWriter[Slot] != NoPass) {
            AddEdge(LastWriter[Slot], PassIndex);
            ActiveReaders[Slot].push_back(PassIndex);
        } else if (StartsUndefined && FirstWriter[Slot] != NoPass) {
            AddEdge(FirstWriter[Slot], PassIndex);
            DeferredFirstWriteReaders[Slot].push_back(PassIndex);
        } else {
            ActiveReaders[Slot].push_back(PassIndex);
        }
    }

private:
    std::vector<u32> FirstWriter;
    std::vector<u32> LastWriter;
    std::vector<std::vector<u32>> ActiveReaders;
    std::vector<std::vector<u32>> DeferredFirstWriteReaders;
};

}  // namespace

struct RenderGraph::PassEdges {
    std::vector<std::vector<u32>> Forward;
    std::vector<std::vector<u32>> Reverse;

    explicit PassEdges(u32 PassCount)
        : Forward(PassCount)
        , Reverse(PassCount) {}

    void AddUnique(u32 FromPass, u32 ToPass) {
        if (FromPass == ToPass) {
            return;
        }
        auto& Adj = Forward[FromPass];
        if (std::ranges::find(Adj, ToPass) == Adj.end()) {
            Adj.push_back(ToPass);
            Reverse[ToPass].push_back(FromPass);
        }
    }
};

std::vector<u32> RenderGraph::TextureSubresourceOffsets() const {
    std::vector<u32> TextureSubOffsets(Textures.size() + 1u, 0u);
    for (usize TextureIndex = 0; TextureIndex < Textures.size(); ++TextureIndex) {
        const u32 SubCount = Textures[TextureIndex]->MipLevels * Textures[TextureIndex]->ArrayLayers;
        TextureSubOffsets[TextureIndex + 1u] = TextureSubOffsets[TextureIndex] + SubCount;
    }
    return TextureSubOffsets;
}

template <typename Function>
void RenderGraph::ForEachTextureSubresource(
    const TextureAccess& Access,
    std::span<const u32> TextureSubOffsets,
    Function&& Visit
) const {
    const u32 BaseOffset = TextureSubOffsets[Access.Texture];
    const u32 Layers = Textures[Access.Texture]->ArrayLayers;
    const u32 SubCount = Textures[Access.Texture]->MipLevels * Layers;
    if (Access.UseSubresource) {
        const u32 LocalIndex = Access.MipLevel * Layers + Access.ArrayLayer;
        if (LocalIndex < SubCount) {
            Visit(BaseOffset + LocalIndex);
        }
    } else {
        for (u32 LocalIndex = 0; LocalIndex < SubCount; ++LocalIndex) {
            Visit(BaseOffset + LocalIndex);
        }
    }
}

RenderGraph::PassEdges RenderGraph::BuildPassEdges(std::span<const u32> TextureSubOffsets) const {
    const auto PassCount = static_cast<u32>(Passes.size());
    PassEdges Edges(PassCount);
    const auto AddEdge = [&Edges](u32 FromPass, u32 ToPass) {
        Edges.AddUnique(FromPass, ToPass);
    };

    ResourceHazardTracker TextureHazards(TextureSubOffsets.back());
    ResourceHazardTracker BufferHazards(Buffers.size());
    for (u32 PassIndex = 0; PassIndex < PassCount; ++PassIndex) {
        for (const TextureAccess& Access : Passes[PassIndex].TextureAccesses) {
            if (Access.IsWrite) {
                ForEachTextureSubresource(Access, TextureSubOffsets, [&](u32 SubGlobalIndex) {
                    TextureHazards.NoteWriter(SubGlobalIndex, PassIndex);
                });
            }
        }
        for (const BufferAccess& Access : Passes[PassIndex].BufferAccesses) {
            if (Access.IsWrite) {
                BufferHazards.NoteWriter(Access.Buffer, PassIndex);
            }
        }
    }

    for (u32 PassIndex = 0; PassIndex < PassCount; ++PassIndex) {
        const PassNode& Pass = Passes[PassIndex];
        for (const TextureAccess& Access : Pass.TextureAccesses) {
            const bool StartsUndefined = Textures[Access.Texture]->State == rhi::ResourceState::Undefined;
            ForEachTextureSubresource(Access, TextureSubOffsets, [&](u32 SubGlobalIndex) {
                if (Access.IsWrite) {
                    TextureHazards.Write(SubGlobalIndex, PassIndex, AddEdge);
                } else {
                    TextureHazards.Read(SubGlobalIndex, PassIndex, StartsUndefined, AddEdge);
                }
            });
        }
        for (const BufferAccess& Access : Pass.BufferAccesses) {
            const u32 BufferIndex = Access.Buffer;
            if (Access.IsWrite) {
                BufferHazards.Write(BufferIndex, PassIndex, AddEdge);
            } else {
                const bool StartsUndefined = Buffers[BufferIndex]->State == rhi::ResourceState::Undefined;
                BufferHazards.Read(BufferIndex, PassIndex, StartsUndefined, AddEdge);
            }
        }
    }
    return Edges;
}

std::vector<bool> RenderGraph::FindLivePasses(const PassEdges& Edges) const {
    const auto PassCount = static_cast<u32>(Passes.size());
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
        for (u32 Producer : Edges.Reverse[Current]) {
            if (!LivePasses[Producer]) {
                LivePasses[Producer] = true;
                WorkQueue.push(Producer);
            }
        }
    }
    return LivePasses;
}

bool RenderGraph::SchedulePasses(const PassEdges& Edges, const std::vector<bool>& LivePasses) {
    const auto PassCount = static_cast<u32>(Passes.size());
    std::vector<u32> InDegree(PassCount, 0);
    u32 LiveCount = 0;
    for (u32 PassIndex = 0; PassIndex < PassCount; ++PassIndex) {
        if (!LivePasses[PassIndex]) {
            Passes[PassIndex].Culled = true;
            ++CulledPassCount;
            continue;
        }
        ++LiveCount;
        for (u32 Producer : Edges.Reverse[PassIndex]) {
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

        for (u32 Dependent : Edges.Forward[Current]) {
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
    return true;
}

void RenderGraph::EmitOrMergeTextureBarrier(PassNode& Pass, const rhi::TextureBarrier& Barrier) {
    if (Barrier.Texture.IsValid()) {
        for (rhi::TextureBarrier& Existing : Pass.SynthesizedTextureBarriers) {
            if (Existing.Texture == Barrier.Texture && Existing.BaseMipLevel == Barrier.BaseMipLevel &&
                Existing.MipLevelCount == Barrier.MipLevelCount && Existing.BaseArrayLayer == Barrier.BaseArrayLayer &&
                Existing.ArrayLayerCount == Barrier.ArrayLayerCount) {
                if (!IsWriteResourceState(Existing.After) || IsWriteResourceState(Barrier.After)) {
                    Existing.After = Barrier.After;
                }
                return;
            }
        }
        Pass.SynthesizedTextureBarriers.push_back(Barrier);
    }
    ++TotalSynthesizedBarriers;
}

rhi::ResourceState RenderGraph::EmitOrMergeBufferBarrier(
    PassNode& Pass,
    rhi::BufferHandle Handle,
    rhi::ResourceState Before,
    rhi::ResourceState After
) {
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
}

void RenderGraph::TransitionTexture(
    PassNode& Pass,
    const TextureAccess& Access,
    u32 BaseOffset,
    std::vector<rhi::ResourceState>& CurrentTextureSubStates
) {
    const GraphTexture& Texture = *Textures[Access.Texture];
    const u32 Mips = Texture.MipLevels;
    const u32 Layers = Texture.ArrayLayers;
    const std::span<rhi::ResourceState> States =
        std::span(CurrentTextureSubStates).subspan(BaseOffset, static_cast<usize>(Mips) * Layers);
    // Moves the layers [FirstLayer, FirstLayer + LayerCount) of one mip, which all have the same state.
    const auto TransitionLayers = [&](u32 Mip, u32 FirstLayer, u32 LayerCount) {
        const std::span<rhi::ResourceState> Run =
            States.subspan((static_cast<usize>(Mip) * Layers) + FirstLayer, LayerCount);
        if (NeedsBarrier(Run.front(), Access.State, Access.IsWrite)) {
            EmitOrMergeTextureBarrier(
                Pass,
                rhi::TextureBarrier{
                    .Texture = Texture.Handle,
                    .Before = Run.front(),
                    .After = Access.State,
                    .BaseMipLevel = Mip,
                    .MipLevelCount = 1u,
                    .BaseArrayLayer = FirstLayer,
                    .ArrayLayerCount = LayerCount,
                }
            );
            std::ranges::fill(Run, Access.State);
        }
    };

    if (Access.UseSubresource && States.size() > 1u) {
        if (Access.MipLevel < Mips && Access.ArrayLayer < Layers) {
            TransitionLayers(Access.MipLevel, Access.ArrayLayer, 1u);
        }
        return;
    }

    // A barrier that this pass already has can only be merged with one for the same layers.
    const bool PassAlreadyMovesTexture =
        std::ranges::any_of(Pass.SynthesizedTextureBarriers, [&](const rhi::TextureBarrier& Barrier) {
            return Barrier.Texture == Texture.Handle;
        });
    const bool OneState = std::ranges::adjacent_find(States, std::ranges::not_equal_to{}) == States.end();
    if (OneState && !PassAlreadyMovesTexture) {
        if (NeedsBarrier(States.front(), Access.State, Access.IsWrite)) {
            constexpr u32 All = 0xFFFFFFFFu;
            EmitOrMergeTextureBarrier(
                Pass,
                rhi::TextureBarrier{
                    .Texture = Texture.Handle,
                    .Before = States.front(),
                    .After = Access.State,
                    .BaseMipLevel = 0u,
                    .MipLevelCount = All,
                    .BaseArrayLayer = 0u,
                    .ArrayLayerCount = All,
                }
            );
            std::ranges::fill(States, Access.State);
        }
        return;
    }

    for (u32 Mip = 0u; Mip < Mips; ++Mip) {
        for (u32 Layer = 0u; Layer < Layers;) {
            const std::span<const rhi::ResourceState> Rest =
                States.subspan((static_cast<usize>(Mip) * Layers) + Layer, Layers - Layer);
            const auto RunEnd = std::ranges::find_if(Rest, [&](rhi::ResourceState State) {
                return State != Rest.front();
            });
            const u32 LayerCount = PassAlreadyMovesTexture ? 1u : static_cast<u32>(RunEnd - Rest.begin());
            TransitionLayers(Mip, Layer, LayerCount);
            Layer += LayerCount;
        }
    }
}

void RenderGraph::SynthesizeBarriers(std::span<const u32> TextureSubOffsets) {
    std::vector<rhi::ResourceState> CurrentTextureSubStates(TextureSubOffsets.back());
    for (usize TextureIndex = 0; TextureIndex < Textures.size(); ++TextureIndex) {
        const u32 Start = TextureSubOffsets[TextureIndex];
        const u32 End = TextureSubOffsets[TextureIndex + 1u];
        for (u32 SubIndex = Start; SubIndex < End; ++SubIndex) {
            CurrentTextureSubStates[SubIndex] = Textures[TextureIndex]->State;
        }
    }

    std::vector<rhi::ResourceState> CurrentBufferState(Buffers.size());
    for (usize Index = 0; Index < Buffers.size(); ++Index) {
        CurrentBufferState[Index] = Buffers[Index]->State;
    }

    for (u32 PassIndex : ScheduledPassOrder) {
        PassNode& Pass = Passes[PassIndex];
        for (const TextureAccess& Access : Pass.TextureAccesses) {
            TransitionTexture(Pass, Access, TextureSubOffsets[Access.Texture], CurrentTextureSubStates);
        }
        for (const BufferAccess& Access : Pass.BufferAccesses) {
            const u32 BufferIndex = Access.Buffer;
            const rhi::ResourceState PreviousState = CurrentBufferState[BufferIndex];
            if (NeedsBarrier(PreviousState, Access.State, Access.IsWrite)) {
                CurrentBufferState[BufferIndex] =
                    EmitOrMergeBufferBarrier(Pass, Buffers[BufferIndex]->Handle, PreviousState, Access.State);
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
        PLANA_ASSERT(AllSame, "a frame must leave all mips and layers of a texture in one state");
        Textures[TextureIndex]->State = FirstState;
    }
    for (usize Index = 0; Index < Buffers.size(); ++Index) {
        Buffers[Index]->State = CurrentBufferState[Index];
    }
}

bool RenderGraph::Compile() {
    PLANA_PROFILE_SCOPE("RenderGraph::Compile");
    ScheduledPassOrder.clear();
    CulledPassCount = 0;
    TotalSynthesizedBarriers = 0;
    Compiled = false;

    if (Passes.empty()) {
        Compiled = true;
        return true;
    }
    for (PassNode& Pass : Passes) {
        Pass.SynthesizedTextureBarriers.clear();
        Pass.SynthesizedBufferBarriers.clear();
        Pass.Culled = false;
    }

    const std::vector<u32> TextureSubOffsets = TextureSubresourceOffsets();
    const PassEdges Edges = BuildPassEdges(TextureSubOffsets);
    if (!SchedulePasses(Edges, FindLivePasses(Edges))) {
        return false;
    }
    SynthesizeBarriers(TextureSubOffsets);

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
                const rhi::TextureHandle TextureHandle = ColorBind.Target;
                if (RenderInfo.RenderAreaWidth == 0) {
                    const rhi::TextureDescription Description = RhiDevice.GetTextureDescription(TextureHandle);
                    RenderInfo.RenderAreaWidth = std::max(1u, Description.Width >> ColorBind.MipLevel);
                    RenderInfo.RenderAreaHeight = std::max(1u, Description.Height >> ColorBind.MipLevel);
                }
                RenderInfo.ColorAttachments.push_back(
                    rhi::RenderAttachment{
                        .Texture = TextureHandle,
                        .ClearOnLoad = ColorBind.ClearOnLoad,
                        .Store = true,
                        .ClearColor = ColorBind.ClearColor,
                        .UseSubresource = ColorBind.UseSubresource,
                        .MipLevel = ColorBind.MipLevel,
                        .ArrayLayer = ColorBind.ArrayLayer,
                    }
                );
            }

            if (Pass.HasDepthAttachment) {
                const rhi::TextureHandle DepthHandle = Pass.DepthAttachment.Target;
                if (RenderInfo.RenderAreaWidth == 0) {
                    const rhi::TextureDescription Description = RhiDevice.GetTextureDescription(DepthHandle);
                    RenderInfo.RenderAreaWidth = std::max(1u, Description.Width >> Pass.DepthAttachment.MipLevel);
                    RenderInfo.RenderAreaHeight = std::max(1u, Description.Height >> Pass.DepthAttachment.MipLevel);
                }
                RenderInfo.HasDepthAttachment = true;
                RenderInfo.DepthAttachment = rhi::RenderAttachment{
                    .Texture = DepthHandle,
                    .ClearOnLoad = Pass.DepthAttachment.ClearOnLoad,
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

core::Json RenderGraph::Inspect() const {
    core::Json ScheduledJson = core::Json::MakeArray();
    for (u32 PassIndex : ScheduledPassOrder) {
        const PassNode& Pass = Passes[PassIndex];
        core::Json BarriersJson = core::Json::MakeArray();
        for (const rhi::TextureBarrier& Barrier : Pass.SynthesizedTextureBarriers) {
            BarriersJson.PushBack({
                {"kind", "texture"},
                {"before", core::EnumName(Barrier.Before)},
                {"after", core::EnumName(Barrier.After)},
            });
        }
        for (const rhi::BufferBarrier& Barrier : Pass.SynthesizedBufferBarriers) {
            BarriersJson.PushBack({
                {"kind", "buffer"},
                {"before", core::EnumName(Barrier.Before)},
                {"after", core::EnumName(Barrier.After)},
            });
        }
        ScheduledJson.PushBack({
            {"name", Pass.Name},
            {"barriers", BarriersJson},
        });
    }

    core::Json CulledJson = core::Json::MakeArray();
    for (const PassNode& Pass : Passes) {
        if (Pass.Culled) {
            CulledJson.PushBack(Pass.Name);
        }
    }

    return core::Json{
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
