#include <algorithm>
#include <memory>
#include <span>
#include <vector>

#include "RendererState.h"

namespace plana::render {

// A crowd that grows by one character a tick does not make a new buffer every tick.
bool Renderer::ImplState::EnsureRoomToGrow(
    GraphBuffer& Buffer,
    usize SizeBytes,
    const char* Name,
    rhi::MemoryUsage Memory
) {
    return Buffer.GetSizeBytes() >= SizeBytes || EnsureStorageBuffer(Buffer, SizeBytes + SizeBytes / 2u, Name, Memory);
}

bool Renderer::ImplState::PlaceDeformedVertices(FrameState& F) {
    if (F.DeformedVertexCount == 0u) {
        return true;
    }
    const std::optional<u32> OutputBase = AssetCache.ReserveDeformedVertices(F.DeformedVertexCount);
    if (!OutputBase) {
        return false;
    }
    if (!EnsureRoomToGrow(
            Deform.DeformedVertexBuffer,
            F.DeformedVertexCount * sizeof(GpuDeformedVertex),
            "DeformedVertices"
        )) {
        PLANA_LOG_ERROR("No memory for {} deformed vertices", F.DeformedVertexCount);
        return false;
    }
    for (GpuInstanceData& Instance : F.CpuInstances) {
        if ((Instance.Flags & interop::InstanceFlagDeformed) != 0u) {
            Instance.BaseVertex = static_cast<i32>(*OutputBase + Instance.DeformedVertexBase);
        }
    }
    for (GpuDeformJob& Job : F.DeformJobs) {
        Job.OutputVertexBase = *OutputBase + Job.DeformedVertexBase;
    }
    Sea.OutputVertexBase = *OutputBase + Sea.DeformedVertexBase;
    return true;
}

// A tick's palettes stay on the GPU for as long as frames need them.
bool Renderer::ImplState::UploadPoses(const RenderPoses& Poses, u32 RingSlot) {
    if (Poses.GetMatrixCount() == 0u) {
        return true;
    }
    for (const std::shared_ptr<const BonePaletteList>& Palettes : {Poses.From, Poses.To}) {
        const auto Uploaded = std::ranges::find(Deform.TickPalettes, Palettes, &TickPaletteBuffer::Palettes);
        if (Uploaded != Deform.TickPalettes.end()) {
            Uploaded->ReadByRingSlot = RingSlot;
            continue;
        }
        const auto Free = std::ranges::find_if(Deform.TickPalettes, [](const TickPaletteBuffer& Buffer) {
            return Buffer.Palettes == nullptr && !Buffer.ReadByRingSlot;
        });
        const usize SizeBytes = Palettes->Matrices.size() * sizeof(core::Mat4);
        if (!EnsureRoomToGrow(Free->Matrices, SizeBytes, "TickPalette", rhi::MemoryUsage::CpuToGpu) ||
            !Free->Matrices.Upload(RhiDevice, Palettes->Matrices.data(), SizeBytes)) {
            PLANA_LOG_ERROR("The {} bones of this frame could not be uploaded", Palettes->Matrices.size());
            return false;
        }
        Free->Palettes = Palettes;
        Free->ReadByRingSlot = RingSlot;
    }
    return true;
}

bool Renderer::ImplState::UploadDeformJobs(FrameState& F) {
    const RenderPoses& Current = ActiveScene.Poses;
    const RenderPoses& Previous = ActiveScene.PreviousPoses;
    for (TickPaletteBuffer& Buffer : Deform.TickPalettes) {
        if (!std::ranges::contains(std::array{Current.From, Current.To, Previous.From, Previous.To}, Buffer.Palettes)) {
            Buffer.Palettes.reset();
        }
        if (Buffer.ReadByRingSlot == F.RingSlot) {
            Buffer.ReadByRingSlot.reset();
        }
    }
    if (F.DeformJobs.empty()) {
        return true;
    }
    // Jobs with the same number of vertices go into one dispatch.
    std::ranges::stable_sort(F.DeformJobs, {}, &GpuDeformJob::VertexCount);
    const usize PaletteBytes =
        (static_cast<usize>(Current.GetMatrixCount()) + Previous.GetMatrixCount()) * sizeof(core::Mat4);
    return UploadPoses(Current, F.RingSlot) && UploadPoses(Previous, F.RingSlot) &&
        EnsureRoomToGrow(Deform.BonePalette, PaletteBytes, "BonePalette") &&
        Deform.Jobs.Upload(RhiDevice, F.RingSlot, std::as_bytes(std::span(F.DeformJobs)));
}

GraphBuffer& Renderer::ImplState::GetTickPalette(const std::shared_ptr<const BonePaletteList>& Palettes) {
    return std::ranges::find(Deform.TickPalettes, Palettes, &TickPaletteBuffer::Palettes)->Matrices;
}

void Renderer::ImplState::AddBlendPosesPass(const RenderPoses& Poses, u32 OutputBase) {
    if (Poses.GetMatrixCount() == 0u) {
        return;
    }
    Graph.AddPass(
        "BlendPosesPass",
        [&](RenderGraph::PassBuilder& Builder) {
            return BlendPosesPushConstants{
                .FromBufferBindless = Builder.ReadBuffer(GetTickPalette(Poses.From)),
                .ToBufferBindless = Builder.ReadBuffer(GetTickPalette(Poses.To)),
                .OutputBufferBindless = Builder.WriteBuffer(Deform.BonePalette),
                .OutputBase = OutputBase,
                .MatrixCount = Poses.GetMatrixCount(),
                .Alpha = Poses.Alpha,
            };
        },
        [this](rhi::CommandList& PassCommand, const BlendPosesPushConstants& Push) {
            constexpr u32 GroupSize = 64u;
            PassCommand.BindComputePipeline(Pipelines.BlendPosesPipeline);
            PassCommand.PushComputeConstants(Pipelines.BlendPosesPipeline, &Push, sizeof(Push), 0);
            PassCommand.Dispatch((Push.MatrixCount + GroupSize - 1u) / GroupSize, 1, 1);
        }
    );
}

void Renderer::ImplState::AddDeformPass(const FrameState& F) {
    for (const GpuDeformJob& Job : F.DeformJobs) {
        LastStats.DeformedVertices += Job.VertexCount;
    }
    if (F.DeformJobs.empty()) {
        return;
    }
    AddBlendPosesPass(ActiveScene.Poses, 0u);
    AddBlendPosesPass(ActiveScene.PreviousPoses, ActiveScene.Poses.GetMatrixCount());
    Graph.AddPass(
        "DeformMeshPass",
        [&](RenderGraph::PassBuilder& Builder) {
            return DeformPushConstants{
                .JobBufferBindless = Deform.Jobs.GetBindlessIndex(F.RingSlot),
                .VertexBufferBindless = Builder.WriteBuffer(AssetCache.GetVertexBuffer()),
                .DeformedVertexBufferBindless = Builder.WriteBuffer(Deform.DeformedVertexBuffer),
                .ExtraVertexBufferBindless = Builder.ReadBuffer(AssetCache.GetExtraVertexBuffer()),
                .SkinVertexBufferBindless = Builder.ReadBuffer(AssetCache.GetSkinVertexBuffer()),
                .BonePaletteBufferBindless =
                    Deform.BonePalette.IsValid() ? Builder.ReadBuffer(Deform.BonePalette) : InvalidBindlessIndex,
                .MorphDeltaBufferBindless = Builder.ReadBuffer(AssetCache.GetMorphDeltaBuffer()),
                .ActiveMorphBufferBindless = FrameBuffers.ActiveMorphs.GetBindlessIndex(F.RingSlot),
            };
        },
        [this, &F](rhi::CommandList& PassCommand, DeformPushConstants Push) {
            constexpr u32 GroupSize = 64u;
            PassCommand.BindComputePipeline(Pipelines.DeformMeshPipeline);
            for (auto First = F.DeformJobs.begin(); First != F.DeformJobs.end();) {
                const auto Last = std::ranges::upper_bound(
                    First,
                    F.DeformJobs.end(),
                    First->VertexCount,
                    {},
                    &GpuDeformJob::VertexCount
                );
                Push.FirstJob = static_cast<u32>(First - F.DeformJobs.begin());
                PassCommand.PushComputeConstants(Pipelines.DeformMeshPipeline, &Push, sizeof(Push), 0);
                PassCommand
                    .Dispatch((First->VertexCount + GroupSize - 1u) / GroupSize, static_cast<u32>(Last - First), 1);
                First = Last;
            }
        }
    );
}

}  // namespace plana::render
