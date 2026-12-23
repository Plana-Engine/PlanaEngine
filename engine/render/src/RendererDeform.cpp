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
    if (F.DeformedVertexCount > Deform.DeformedVertexCapacity) {
        const u32 Capacity = F.DeformedVertexCount + F.DeformedVertexCount / 2u;
        Deform.DeformedVertexCapacity = 0;
        if (!EnsureGpuStorageBuffer(
                Deform.DeformedVertexBuffer,
                Deform.DeformedVertexBindless,
                static_cast<usize>(Capacity) * sizeof(GpuDeformedVertex),
                "DeformedVertices"
            )) {
            PLANA_LOG_ERROR("No memory for {} deformed vertices", F.DeformedVertexCount);
            return false;
        }
        Deform.DeformedVertexCapacity = Capacity;
    }
    for (GpuInstanceData& Instance : F.CpuInstances) {
        if ((Instance.Flags & interop::InstanceFlagDeformed) != 0u) {
            Instance.BaseVertex = static_cast<i32>(*OutputBase + Instance.DeformedVertexBase);
        }
    }
    for (DeformPushConstants& Job : F.DeformJobs) {
        Job.OutputVertexBase = *OutputBase + Job.DeformedVertexBase;
    }
    return true;
}

void Renderer::ImplState::AddDeformPass(FrameState& F) {
    LastStats.DeformedVertices = F.DeformedVertexCount;
    if (F.DeformJobs.empty()) {
        return;
    }
    // The buffer keeps nothing between frames; last frame's shaders may still be reading it.
    F.RenderGraphDeformedVertices =
        Graph.ImportBuffer("DeformedVertices", Deform.DeformedVertexBuffer, rhi::ResourceState::ShaderRead);
    for (DeformPushConstants& Job : F.DeformJobs) {
        Job.VertexBufferBindless = AssetCache.GetVertexBindlessIndex();
        Job.DeformedVertexBufferBindless = Deform.DeformedVertexBindless;
        Job.ExtraVertexBufferBindless = AssetCache.GetExtraVertexBindlessIndex();
        Job.SkinVertexBufferBindless = AssetCache.GetSkinVertexBindlessIndex();
        Job.BonePaletteBufferBindless = FrameBuffers.BonePaletteBindless[F.RingSlot];
        Job.MorphDeltaBufferBindless = AssetCache.GetMorphDeltaBindlessIndex();
        Job.ActiveMorphBufferBindless = FrameBuffers.ActiveMorphBindless[F.RingSlot];
    }
    Graph.AddPass(
        "DeformMeshPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteBuffer(F.RenderGraphVertices, rhi::ResourceState::StorageReadWrite);
            Builder.WriteBuffer(F.RenderGraphDeformedVertices, rhi::ResourceState::StorageReadWrite);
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
