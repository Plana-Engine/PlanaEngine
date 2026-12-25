#include "RendererState.h"

namespace plana::render {

bool Renderer::ImplState::PlaceDeformedVertices(FrameState& F) {
    if (F.DeformedVertexCount == 0u) {
        return true;
    }
    const std::optional<u32> OutputBase = AssetCache.ReserveDeformedVertices(F.DeformedVertexCount);
    if (!OutputBase) {
        return false;
    }
    const usize NeededBytes = F.DeformedVertexCount * sizeof(GpuDeformedVertex);
    if (Deform.DeformedVertexBuffer.GetSizeBytes() < NeededBytes &&
        !EnsureStorageBuffer(Deform.DeformedVertexBuffer, NeededBytes + NeededBytes / 2u, "DeformedVertices")) {
        PLANA_LOG_ERROR("No memory for {} deformed vertices", F.DeformedVertexCount);
        return false;
    }
    for (GpuInstanceData& Instance : F.CpuInstances) {
        if ((Instance.Flags & interop::InstanceFlagDeformed) != 0u) {
            Instance.BaseVertex = static_cast<i32>(*OutputBase + Instance.DeformedVertexBase);
        }
    }
    for (DeformPushConstants& Job : F.DeformJobs) {
        Job.OutputVertexBase = *OutputBase + Job.DeformedVertexBase;
    }
    Sea.OutputVertexBase = *OutputBase + Sea.DeformedVertexBase;
    return true;
}

void Renderer::ImplState::AddDeformPass(FrameState& F) {
    for (const DeformPushConstants& Job : F.DeformJobs) {
        LastStats.DeformedVertices += Job.VertexCount;
    }
    if (F.DeformJobs.empty()) {
        return;
    }
    Graph.AddPass(
        "DeformMeshPass",
        [&](RenderGraph::PassBuilder& Builder) {
            const u32 Vertices = Builder.WriteBuffer(AssetCache.GetVertexBuffer());
            const u32 DeformedVertices = Builder.WriteBuffer(Deform.DeformedVertexBuffer);
            const u32 ExtraVertices = Builder.ReadBuffer(AssetCache.GetExtraVertexBuffer());
            const u32 SkinVertices = Builder.ReadBuffer(AssetCache.GetSkinVertexBuffer());
            const u32 MorphDeltas = Builder.ReadBuffer(AssetCache.GetMorphDeltaBuffer());
            for (DeformPushConstants& Job : F.DeformJobs) {
                Job.VertexBufferBindless = Vertices;
                Job.DeformedVertexBufferBindless = DeformedVertices;
                Job.ExtraVertexBufferBindless = ExtraVertices;
                Job.SkinVertexBufferBindless = SkinVertices;
                Job.BonePaletteBufferBindless = FrameBuffers.BonePalette.GetBindlessIndex(F.RingSlot);
                Job.MorphDeltaBufferBindless = MorphDeltas;
                Job.ActiveMorphBufferBindless = FrameBuffers.ActiveMorphs.GetBindlessIndex(F.RingSlot);
            }
        },
        [this, &F](rhi::CommandList& PassCommand) {
            constexpr u32 GroupSize = 64u;
            PassCommand.BindComputePipeline(Pipelines.DeformMeshPipeline);
            for (const DeformPushConstants& Job : F.DeformJobs) {
                PassCommand.PushComputeConstants(Pipelines.DeformMeshPipeline, &Job, sizeof(Job), 0);
                PassCommand.Dispatch((Job.VertexCount + GroupSize - 1u) / GroupSize, 1, 1);
            }
        }
    );
}

}  // namespace plana::render
