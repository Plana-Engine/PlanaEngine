#include "RendererState.h"

namespace plana::render {

namespace {

[[nodiscard]] core::Vec4 GiRayRotation(u64 FrameIndex) {
    const auto Index = static_cast<u32>((FrameIndex % 4096ULL) + 1ULL);
    const f32 U1 = HaltonSequence(Index, 2u);
    const f32 U2 = HaltonSequence(Index, 3u);
    const f32 U3 = HaltonSequence(Index, 5u);
    const f32 TwoPi = 6.28318530718f;
    const f32 A = std::sqrt(1.0f - U1);
    const f32 B = std::sqrt(U1);
    return core::Vec4{
        A * std::sin(TwoPi * U2),
        A * std::cos(TwoPi * U2),
        B * std::sin(TwoPi * U3),
        B * std::cos(TwoPi * U3)
    };
}

}  // namespace

bool Renderer::ImplState::EnsureProbeGiAtlas(
    ProbeGiAtlas& Atlas,
    u32 Rows,
    u32 TexelsPerProbe,
    rhi::Format PixelFormat,
    const char* Name
) {
    if (Atlas.Texture.IsValid() && Atlas.Rows == Rows) {
        return true;
    }
    const u32 TileSize = TexelsPerProbe + 2u;
    Atlas.Rows = Rows;
    return Atlas.Texture.Create(
        RhiDevice,
        rhi::TextureDescription{
            .Width = interop::GiAtlasProbesPerRow * TileSize,
            .Height = Rows * TileSize,
            .PixelFormat = PixelFormat,
            .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
            .DebugName = Name,
        },
        LinearClampSampler
    );
}

bool Renderer::ImplState::WantsProbeGi(const FrameState& F) const {
    return ActiveScene.PostProcess.Gi.Enabled && !ActiveScene.GiVolumes.empty() &&
        Pipelines.GiTracePipeline.IsValid() && Pipelines.GiIrradianceBlendPipeline.IsValid() &&
        Pipelines.GiDistanceBlendPipeline.IsValid() && Pipelines.GiRelocatePipeline.IsValid() &&
        !F.RawVisualizationMode;
}

bool Renderer::ImplState::PrepareProbeGi(FrameState& F, GpuSceneGlobals& Globals) {
    ProbeGi.Active = false;
    if (!RayScene.Active || !WantsProbeGi(F)) {
        return true;
    }
    const RenderGiSettings& Settings = ActiveScene.PostProcess.Gi;
    PLANA_PROFILE_SCOPE("Renderer::PrepareProbeGi");

    const std::vector<u32> Selected = SelectGiVolumes(ActiveScene.GiVolumes);
    std::vector<GiVolumeKey> Keys;
    Keys.reserve(Selected.size());
    ProbeGi.CpuVolumes.clear();
    u32 TotalProbes = 0;
    for (const u32 Index : Selected) {
        const RenderGiVolume& Volume = ActiveScene.GiVolumes[Index];
        const GiVolumeLayout Layout = ComputeGiVolumeLayout(Volume.HalfExtentsM, Volume.ProbeSpacingM);
        const core::Vec3 Center = Volume.WorldPosition.ToCameraRelative(F.Camera.WorldOrigin);
        GpuGiVolume Gpu{};
        Gpu.Origin = core::Vec4{Center + Layout.FirstProbeOffsetM, 0.0f};
        Gpu.Spacing = core::Vec4{Layout.ProbeSpacingM, 0.0f};
        Gpu.CountsAndFirst = {Layout.ProbeCounts[0], Layout.ProbeCounts[1], Layout.ProbeCounts[2], TotalProbes};
        ProbeGi.CpuVolumes.push_back(Gpu);
        TotalProbes += Layout.GetProbeCount();
        Keys.push_back(
            GiVolumeKey{
                .EntityId = Volume.EntityId,
                .WorldPosition = {Volume.WorldPosition.X, Volume.WorldPosition.Y, Volume.WorldPosition.Z},
                .HalfExtentsM = Volume.HalfExtentsM,
                .ProbeSpacingM = Volume.ProbeSpacingM,
            }
        );
    }
    if (TotalProbes == 0u) {
        return true;
    }
    ProbeGi.ResetProbes = Keys != ProbeGi.LayoutKeys;
    ProbeGi.LayoutKeys = std::move(Keys);
    ProbeGi.TotalProbes = TotalProbes;
    ProbeGi.RaysPerProbe = RoundGiRaysPerProbe(ActiveScene.PostProcess.Advanced.GiRaysPerProbe);
    ProbeGi.Update = ScheduleGiProbeUpdates(TotalProbes, Settings.ProbesPerFrame, RenderedFrames);

    const usize ProbeCount = TotalProbes;
    const usize IrradianceTexels = static_cast<usize>(interop::GiIrradianceTexels) * interop::GiIrradianceTexels;
    const usize DistanceTexels = static_cast<usize>(interop::GiDistanceTexels) * interop::GiDistanceTexels;
    const usize Rays = static_cast<usize>(ProbeGi.Update.ProbeCount) * ProbeGi.RaysPerProbe;
    const u32 AtlasRows = (TotalProbes + interop::GiAtlasProbesPerRow - 1u) / interop::GiAtlasProbesPerRow;
    for (GpuGiVolume& Volume : ProbeGi.CpuVolumes) {
        Volume.Origin.w = 1.0f / static_cast<f32>(AtlasRows);
    }
    const usize VolumeBytes = ProbeGi.CpuVolumes.size() * sizeof(GpuGiVolume);
    if (!EnsureStorageBuffer(ProbeGi.Irradiance, ProbeCount * IrradianceTexels * sizeof(core::Vec4), "GiIrradiance") ||
        !EnsureStorageBuffer(ProbeGi.Distance, ProbeCount * DistanceTexels * sizeof(core::Vec2), "GiDistance") ||
        !EnsureStorageBuffer(ProbeGi.ProbeStates, ProbeCount * sizeof(core::Vec4), "GiProbeStates") ||
        !EnsureStorageBuffer(ProbeGi.Rays, std::max<usize>(Rays, 1u) * sizeof(core::Vec4), "GiRays") ||
        !EnsureProbeGiAtlas(
            ProbeGi.IrradianceAtlas,
            AtlasRows,
            interop::GiIrradianceTexels,
            GiIrradianceAtlasFormat,
            "GiIrradianceAtlas"
        ) ||
        !EnsureProbeGiAtlas(
            ProbeGi.DistanceAtlas,
            AtlasRows,
            interop::GiDistanceTexels,
            GiDistanceAtlasFormat,
            "GiDistanceAtlas"
        ) ||
        !ProbeGi.VolumeRing.Ensure(RhiDevice, VolumeBytes, "GiVolumes")) {
        return false;
    }
    ProbeGi.ResetProbes = ProbeGi.ResetProbes || ProbeGi.Irradiance.GetState() == rhi::ResourceState::Undefined ||
        ProbeGi.Distance.GetState() == rhi::ResourceState::Undefined ||
        ProbeGi.ProbeStates.GetState() == rhi::ResourceState::Undefined ||
        ProbeGi.IrradianceAtlas.Texture.GetState() == rhi::ResourceState::Undefined ||
        ProbeGi.DistanceAtlas.Texture.GetState() == rhi::ResourceState::Undefined;
    ProbeGi.VolumeRing.Upload(RhiDevice, F.RingSlot, ProbeGi.CpuVolumes.data(), VolumeBytes);

    Globals.GiVolumeBufferBindless = ProbeGi.VolumeRing.Bindless[F.RingSlot];
    Globals.GiVolumeCount = static_cast<u32>(ProbeGi.CpuVolumes.size());
    Globals.GiIrradianceBindless = ProbeGi.Irradiance.GetIndexForGpuTable();
    Globals.GiDistanceBindless = ProbeGi.Distance.GetIndexForGpuTable();
    Globals.GiIrradianceAtlasBindless = ProbeGi.IrradianceAtlas.Texture.GetIndexForGpuTable();
    Globals.GiDistanceAtlasBindless = ProbeGi.DistanceAtlas.Texture.GetIndexForGpuTable();
    Globals.GiProbeStateBindless = ProbeGi.ProbeStates.GetIndexForGpuTable();
    ProbeGi.Active = true;
    return true;
}

void Renderer::ImplState::AddProbeGiPasses(FrameState& F) {
    if (!ProbeGi.Active) {
        return;
    }
    GiPushConstants Shared{};
    Shared.GlobalsBufferBindless = FrameBuffers.GlobalsBindless[F.RingSlot];
    Shared.TotalProbes = ProbeGi.TotalProbes;
    Shared.FirstProbe = ProbeGi.Update.FirstProbe;
    Shared.ProbeCount = ProbeGi.Update.ProbeCount;
    Shared.RayRotation = GiRayRotation(RenderedFrames);
    Shared.HistoryWeight = ActiveScene.PostProcess.Gi.HistoryWeight;
    Shared.FastHistoryWeight = ActiveScene.PostProcess.Advanced.GiFastHistoryWeight;
    Shared.RaysPerProbe = ProbeGi.RaysPerProbe;
    const u32 ProbeCount = ProbeGi.Update.ProbeCount;

    if (ProbeGi.ResetProbes) {
        Graph.AddPass(
            "GiResetProbesPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteBuffer(ProbeGi.Irradiance, rhi::ResourceState::TransferDestination);
                Builder.WriteBuffer(ProbeGi.Distance, rhi::ResourceState::TransferDestination);
                Builder.WriteBuffer(ProbeGi.ProbeStates, rhi::ResourceState::TransferDestination);
            },
            [this](rhi::CommandList& PassCommand) {
                PassCommand.FillBufferU32(ProbeGi.Irradiance.GetHandle(), 0u, ProbeGi.Irradiance.GetSizeBytes(), 0u);
                PassCommand.FillBufferU32(ProbeGi.Distance.GetHandle(), 0u, ProbeGi.Distance.GetSizeBytes(), 0u);
                PassCommand.FillBufferU32(ProbeGi.ProbeStates.GetHandle(), 0u, ProbeGi.ProbeStates.GetSizeBytes(), 0u);
            }
        );
        for (GraphTexture* Atlas : {&ProbeGi.IrradianceAtlas.Texture, &ProbeGi.DistanceAtlas.Texture}) {
            Graph.AddPass(
                "GiResetAtlasPass",
                [&](RenderGraph::PassBuilder& Builder) {
                    Builder.WriteClearedColor(*Atlas, core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});
                },
                [](rhi::CommandList&) {}
            );
        }
    }
    Graph.AddPass(
        "GiTracePass",
        [&](RenderGraph::PassBuilder& Builder) {
            GiPushConstants Push = Shared;
            ReadRayHitGeometry(F, Builder);
            Push.RayBufferBindless = Builder.WriteBuffer(ProbeGi.Rays);
            return Push;
        },
        [this, ProbeCount](rhi::CommandList& PassCommand, const GiPushConstants& Push) {
            PassCommand.BindComputePipeline(Pipelines.GiTracePipeline);
            PassCommand.PushComputeConstants(Pipelines.GiTracePipeline, &Push, sizeof(Push), 0);
            PassCommand.Dispatch(Push.RaysPerProbe / interop::GiRayGroupSize, ProbeCount);
        }
    );
    Graph.AddPass(
        "GiIrradianceBlendPass",
        [&](RenderGraph::PassBuilder& Builder) {
            GiPushConstants Push = Shared;
            Push.RayBufferBindless = Builder.ReadBuffer(ProbeGi.Rays);
            Builder.ReadBuffer(ProbeGi.ProbeStates);
            Builder.WriteBuffer(ProbeGi.Irradiance);
            return Push;
        },
        [this, ProbeCount](rhi::CommandList& PassCommand, const GiPushConstants& Push) {
            PassCommand.BindComputePipeline(Pipelines.GiIrradianceBlendPipeline);
            PassCommand.PushComputeConstants(Pipelines.GiIrradianceBlendPipeline, &Push, sizeof(Push), 0);
            PassCommand.Dispatch(1u, ProbeCount);
        }
    );
    Graph.AddPass(
        "GiDistanceBlendPass",
        [&](RenderGraph::PassBuilder& Builder) {
            GiPushConstants Push = Shared;
            Push.RayBufferBindless = Builder.ReadBuffer(ProbeGi.Rays);
            Builder.ReadBuffer(ProbeGi.ProbeStates);
            Builder.WriteBuffer(ProbeGi.Distance);
            return Push;
        },
        [this, ProbeCount](rhi::CommandList& PassCommand, const GiPushConstants& Push) {
            PassCommand.BindComputePipeline(Pipelines.GiDistanceBlendPipeline);
            PassCommand.PushComputeConstants(Pipelines.GiDistanceBlendPipeline, &Push, sizeof(Push), 0);
            PassCommand.Dispatch(1u, ProbeCount);
        }
    );
    Graph.AddPass(
        "GiRelocatePass",
        [&](RenderGraph::PassBuilder& Builder) {
            GiPushConstants Push = Shared;
            Push.RayBufferBindless = Builder.ReadBuffer(ProbeGi.Rays);
            Builder.WriteBuffer(ProbeGi.ProbeStates);
            return Push;
        },
        [this, ProbeCount](rhi::CommandList& PassCommand, const GiPushConstants& Push) {
            PassCommand.BindComputePipeline(Pipelines.GiRelocatePipeline);
            PassCommand.PushComputeConstants(Pipelines.GiRelocatePipeline, &Push, sizeof(Push), 0);
            PassCommand.Dispatch((ProbeCount + 31u) / 32u);
        }
    );
    const auto AddAtlasPass = [&](const char* Name,
                                  GraphBuffer& Source,
                                  ProbeGiAtlas& Target,
                                  rhi::GraphicsPipelineHandle Pipeline,
                                  u32 TexelsPerProbe) {
        const u32 TileSize = TexelsPerProbe + 2u;
        const u32 Width = interop::GiAtlasProbesPerRow * TileSize;
        const u32 Height = Target.Rows * TileSize;
        Graph.AddPass(
            Name,
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.ReadBuffer(Source);
                Builder.WriteClearedColor(Target.Texture, core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});
            },
            [this, Shared, Pipeline, Width, Height](rhi::CommandList& PassCommand) {
                PassCommand.SetFullscreenViewport(Width, Height);
                PassCommand.BindGraphicsPipeline(Pipeline);
                PassCommand.PushConstants(Pipeline, &Shared, sizeof(Shared), 0);
                PassCommand.Draw(3, 1, 0, 0);
                ++LastStats.DrawCalls;
            }
        );
    };
    AddAtlasPass(
        "GiIrradianceAtlasPass",
        ProbeGi.Irradiance,
        ProbeGi.IrradianceAtlas,
        Pipelines.GiIrradianceAtlasPipeline,
        interop::GiIrradianceTexels
    );
    AddAtlasPass(
        "GiDistanceAtlasPass",
        ProbeGi.Distance,
        ProbeGi.DistanceAtlas,
        Pipelines.GiDistanceAtlasPipeline,
        interop::GiDistanceTexels
    );
}

}  // namespace plana::render
