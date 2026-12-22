#include "RendererState.h"

namespace plana::render {

namespace {

constexpr u32 GiSkippedInstanceFlags = interop::InstanceFlagHasSkinning | interop::InstanceFlagHasMorph |
    interop::InstanceFlagAlphaBlend | interop::InstanceFlagParticle;

[[nodiscard]] std::array<f32, 12> ToRowMajor3x4(const core::Mat4& Model) {
    const core::Mat4 Rows = glm::transpose(Model);
    std::array<f32, 12> Result{};
    std::memcpy(Result.data(), &Rows[0][0], sizeof(Result));
    return Result;
}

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

bool Renderer::ImplState::EnsureProbeGiBuffer(ProbeGiBuffer& Target, usize SizeBytes, const char* Name) {
    if (Target.Buffer.IsValid() && Target.SizeBytes >= SizeBytes) {
        return true;
    }
    if (!EnsureGpuStorageBuffer(Target.Buffer, Target.Bindless, SizeBytes, Name)) {
        return false;
    }
    Target.State = rhi::ResourceState::Undefined;
    Target.SizeBytes = SizeBytes;
    return true;
}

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
    UnregisterAndDestroyTexture(Atlas.Texture, Atlas.Bindless);
    Atlas = {};
    const u32 TileSize = TexelsPerProbe + 2u;
    Atlas.Texture = RhiDevice.CreateTexture(
        rhi::TextureDescription{
            .Width = interop::GiAtlasProbesPerRow * TileSize,
            .Height = Rows * TileSize,
            .PixelFormat = PixelFormat,
            .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
            .DebugName = Name,
        }
    );
    if (!Atlas.Texture.IsValid()) {
        return false;
    }
    Atlas.Bindless = RhiDevice.RegisterBindlessTexture(Atlas.Texture, LinearClampSampler);
    Atlas.Rows = Rows;
    return Atlas.Bindless != rhi::Device::InvalidBindlessIndex;
}

bool Renderer::ImplState::EnsureProbeGiTopLevel(u32 InstanceCount) {
    if (ProbeGi.TopLevel.IsValid() && InstanceCount <= ProbeGi.TopLevelCapacity) {
        return true;
    }
    if (ProbeGi.TopLevel.IsValid()) {
        RhiDevice.WaitIdle();
        RhiDevice.DestroyAccelerationStructure(ProbeGi.TopLevel);
    }
    const u32 Capacity = std::max(InstanceCount * 2u, 256u);
    ProbeGi.TopLevel = RhiDevice.CreateTopLevelAccelerationStructure(Capacity, "GiSceneTopLevel");
    ProbeGi.TopLevelCapacity = ProbeGi.TopLevel.IsValid() ? Capacity : 0u;
    if (!ProbeGi.TopLevel.IsValid()) {
        return false;
    }
    RhiDevice.SetSceneAccelerationStructure(ProbeGi.TopLevel);
    return true;
}

rhi::AccelerationStructureHandle Renderer::ImplState::FindOrCreateGiBottomLevel(const GiMeshSlice& Slice) {
    if (const auto Found = ProbeGi.BottomLevels.find(Slice); Found != ProbeGi.BottomLevels.end()) {
        return Found->second;
    }
    const u32 VertexCapacity = AssetCache.GetVertexCapacity();
    if (Slice.BaseVertex < 0 || std::cmp_greater_equal(Slice.BaseVertex, VertexCapacity)) {
        return {};
    }
    const rhi::AccelerationStructureHandle BottomLevel = RhiDevice.CreateBottomLevelAccelerationStructure(
        rhi::BottomLevelGeometryDescription{
            .VertexBuffer = AssetCache.GetVertexBuffer(),
            .VertexOffsetBytes = static_cast<u64>(Slice.BaseVertex) * sizeof(asset::PbrStaticVertex),
            .VertexStrideBytes = sizeof(asset::PbrStaticVertex),
            .VertexCount = VertexCapacity - static_cast<u32>(Slice.BaseVertex),
            .IndexBuffer = AssetCache.GetIndexBuffer(),
            .IndexOffsetBytes = static_cast<u64>(Slice.FirstIndex) * sizeof(u32),
            .IndexCount = Slice.IndexCount,
            .DebugName = "GiMeshBottomLevel",
        }
    );
    ProbeGi.BottomLevels.emplace(Slice, BottomLevel);
    if (BottomLevel.IsValid()) {
        ProbeGi.PendingBottomLevelBuilds.push_back(BottomLevel);
    }
    return BottomLevel;
}

void Renderer::ImplState::ReleaseProbeGiBottomLevels() {
    for (const auto& [Slice, BottomLevel] : ProbeGi.BottomLevels) {
        if (BottomLevel.IsValid()) {
            RhiDevice.DestroyAccelerationStructure(BottomLevel);
        }
    }
    ProbeGi.BottomLevels.clear();
    ProbeGi.PendingBottomLevelBuilds.clear();
}

bool Renderer::ImplState::PrepareProbeGi(FrameState& F, GpuSceneGlobals& Globals) {
    ProbeGi.Active = false;
    const RenderGiSettings& Settings = ActiveScene.PostProcess.Gi;
    if (!Settings.Enabled || !RhiDevice.GetProperties().SupportsRayQuery || ActiveScene.GiVolumes.empty() ||
        !Pipelines.GiTracePipeline.IsValid() || !Pipelines.GiIrradianceBlendPipeline.IsValid() ||
        !Pipelines.GiDistanceBlendPipeline.IsValid() || !Pipelines.GiRelocatePipeline.IsValid() ||
        F.RawVisualizationMode) {
        return true;
    }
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
    if (!EnsureProbeGiBuffer(ProbeGi.Irradiance, ProbeCount * IrradianceTexels * sizeof(core::Vec4), "GiIrradiance") ||
        !EnsureProbeGiBuffer(ProbeGi.Distance, ProbeCount * DistanceTexels * sizeof(core::Vec2), "GiDistance") ||
        !EnsureProbeGiBuffer(ProbeGi.ProbeStates, ProbeCount * sizeof(core::Vec4), "GiProbeStates") ||
        !EnsureProbeGiBuffer(ProbeGi.Rays, std::max<usize>(Rays, 1u) * sizeof(core::Vec4), "GiRays") ||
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
    ProbeGi.ResetProbes = ProbeGi.ResetProbes || ProbeGi.Irradiance.State == rhi::ResourceState::Undefined ||
        ProbeGi.Distance.State == rhi::ResourceState::Undefined ||
        ProbeGi.ProbeStates.State == rhi::ResourceState::Undefined ||
        ProbeGi.IrradianceAtlas.State == rhi::ResourceState::Undefined ||
        ProbeGi.DistanceAtlas.State == rhi::ResourceState::Undefined;
    ProbeGi.VolumeRing.Upload(RhiDevice, F.RingSlot, ProbeGi.CpuVolumes.data(), VolumeBytes);

    if (AssetCache.GetGeometryRevision() != ProbeGi.GeometryRevision) {
        ReleaseProbeGiBottomLevels();
        ProbeGi.GeometryRevision = AssetCache.GetGeometryRevision();
    }
    ProbeGi.Instances.clear();
    for (u32 InstanceIndex = 0; InstanceIndex < static_cast<u32>(F.CpuInstances.size()); ++InstanceIndex) {
        const GpuInstanceData& Instance = F.CpuInstances[InstanceIndex];
        if ((Instance.Flags & GiSkippedInstanceFlags) != 0u || Instance.IndexCount == 0u) {
            continue;
        }
        const rhi::AccelerationStructureHandle BottomLevel = FindOrCreateGiBottomLevel(
            GiMeshSlice{
                .FirstIndex = Instance.FirstIndex,
                .IndexCount = Instance.IndexCount,
                .BaseVertex = Instance.BaseVertex
            }
        );
        if (!BottomLevel.IsValid()) {
            continue;
        }
        ProbeGi.Instances.push_back(
            rhi::AccelerationStructureInstance{
                .Transform = ToRowMajor3x4(Instance.CameraRelativeModel),
                .CustomIndex = InstanceIndex,
                .BottomLevel = BottomLevel,
            }
        );
    }
    if (!EnsureProbeGiTopLevel(static_cast<u32>(ProbeGi.Instances.size()))) {
        return false;
    }

    Globals.GiVolumeBufferBindless = ProbeGi.VolumeRing.Bindless[F.RingSlot];
    Globals.GiVolumeCount = static_cast<u32>(ProbeGi.CpuVolumes.size());
    Globals.GiIrradianceBindless = ProbeGi.Irradiance.Bindless;
    Globals.GiDistanceBindless = ProbeGi.Distance.Bindless;
    Globals.GiIrradianceAtlasBindless = ProbeGi.IrradianceAtlas.Bindless;
    Globals.GiDistanceAtlasBindless = ProbeGi.DistanceAtlas.Bindless;
    Globals.GiProbeStateBindless = ProbeGi.ProbeStates.Bindless;
    ProbeGi.Active = true;
    return true;
}

void Renderer::ImplState::AddProbeGiPasses(FrameState& F) {
    if (!ProbeGi.Active) {
        return;
    }
    F.RenderGraphGiIrradiance = Graph.ImportBuffer("GiIrradiance", ProbeGi.Irradiance.Buffer, ProbeGi.Irradiance.State);
    F.RenderGraphGiDistance = Graph.ImportBuffer("GiDistance", ProbeGi.Distance.Buffer, ProbeGi.Distance.State);
    F.RenderGraphGiIrradianceAtlas =
        Graph.ImportTexture("GiIrradianceAtlas", ProbeGi.IrradianceAtlas.Texture, ProbeGi.IrradianceAtlas.State);
    F.RenderGraphGiDistanceAtlas =
        Graph.ImportTexture("GiDistanceAtlas", ProbeGi.DistanceAtlas.Texture, ProbeGi.DistanceAtlas.State);
    F.RenderGraphGiProbeStates =
        Graph.ImportBuffer("GiProbeStates", ProbeGi.ProbeStates.Buffer, ProbeGi.ProbeStates.State);
    F.RenderGraphGiRays = Graph.ImportBuffer("GiRays", ProbeGi.Rays.Buffer, ProbeGi.Rays.State);
    F.RenderGraphGiVolumes =
        Graph.ImportBuffer("GiVolumes", ProbeGi.VolumeRing.Buffers[F.RingSlot], rhi::ResourceState::ShaderRead);

    GiPushConstants Push{};
    Push.GlobalsBufferBindless = FrameBuffers.GlobalsBindless[F.RingSlot];
    Push.RayBufferBindless = ProbeGi.Rays.Bindless;
    Push.InstanceBufferBindless = FrameBuffers.InstanceBindless[F.RingSlot];
    Push.VertexBufferBindless = AssetCache.GetVertexBindlessIndex();
    Push.IndexBufferBindless = AssetCache.GetIndexBindlessIndex();
    Push.TotalProbes = ProbeGi.TotalProbes;
    Push.FirstProbe = ProbeGi.Update.FirstProbe;
    Push.ProbeCount = ProbeGi.Update.ProbeCount;
    Push.RayRotation = GiRayRotation(RenderedFrames);
    Push.HistoryWeight = ActiveScene.PostProcess.Gi.HistoryWeight;
    Push.FastHistoryWeight = ActiveScene.PostProcess.Advanced.GiFastHistoryWeight;
    Push.RaysPerProbe = ProbeGi.RaysPerProbe;
    const u32 ProbeCount = ProbeGi.Update.ProbeCount;

    if (ProbeGi.ResetProbes) {
        Graph.AddPass(
            "GiResetProbesPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteBuffer(F.RenderGraphGiIrradiance, rhi::ResourceState::TransferDestination);
                Builder.WriteBuffer(F.RenderGraphGiDistance, rhi::ResourceState::TransferDestination);
                Builder.WriteBuffer(F.RenderGraphGiProbeStates, rhi::ResourceState::TransferDestination);
            },
            [this](rhi::CommandList& PassCommand) {
                PassCommand.FillBufferU32(ProbeGi.Irradiance.Buffer, 0u, ProbeGi.Irradiance.SizeBytes, 0u);
                PassCommand.FillBufferU32(ProbeGi.Distance.Buffer, 0u, ProbeGi.Distance.SizeBytes, 0u);
                PassCommand.FillBufferU32(ProbeGi.ProbeStates.Buffer, 0u, ProbeGi.ProbeStates.SizeBytes, 0u);
            }
        );
        for (const RenderGraphTextureHandle Atlas : {F.RenderGraphGiIrradianceAtlas, F.RenderGraphGiDistanceAtlas}) {
            Graph.AddPass(
                "GiResetAtlasPass",
                [&](RenderGraph::PassBuilder& Builder) {
                    Builder.WriteColor(Atlas, true, core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});
                },
                [](rhi::CommandList&) {}
            );
        }
    }
    Graph.AddPass(
        "GiTracePass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadBuffer(F.RenderGraphGlobals, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphInstances, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphMaterials, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphGiVolumes, rhi::ResourceState::ShaderRead);
            Builder.ReadTexture(F.RenderGraphGiIrradianceAtlas, rhi::ResourceState::ShaderRead);
            Builder.ReadTexture(F.RenderGraphGiDistanceAtlas, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphGiProbeStates, rhi::ResourceState::ShaderRead);
            Builder.WriteBuffer(F.RenderGraphGiRays, rhi::ResourceState::StorageReadWrite);
        },
        [this, Push, ProbeCount](rhi::CommandList& PassCommand) {
            for (const rhi::AccelerationStructureHandle BottomLevel : ProbeGi.PendingBottomLevelBuilds) {
                PassCommand.BuildBottomLevelAccelerationStructure(BottomLevel);
            }
            ProbeGi.PendingBottomLevelBuilds.clear();
            PassCommand.BuildTopLevelAccelerationStructure(ProbeGi.TopLevel, ProbeGi.Instances);
            PassCommand.BindComputePipeline(Pipelines.GiTracePipeline);
            PassCommand.PushComputeConstants(Pipelines.GiTracePipeline, &Push, sizeof(Push), 0);
            PassCommand.Dispatch(Push.RaysPerProbe / interop::GiRayGroupSize, ProbeCount);
        }
    );
    Graph.AddPass(
        "GiIrradianceBlendPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadBuffer(F.RenderGraphGlobals, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphGiRays, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphGiProbeStates, rhi::ResourceState::ShaderRead);
            Builder.WriteBuffer(F.RenderGraphGiIrradiance, rhi::ResourceState::StorageReadWrite);
        },
        [this, Push, ProbeCount](rhi::CommandList& PassCommand) {
            PassCommand.BindComputePipeline(Pipelines.GiIrradianceBlendPipeline);
            PassCommand.PushComputeConstants(Pipelines.GiIrradianceBlendPipeline, &Push, sizeof(Push), 0);
            PassCommand.Dispatch(1u, ProbeCount);
        }
    );
    Graph.AddPass(
        "GiDistanceBlendPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadBuffer(F.RenderGraphGlobals, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphGiVolumes, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphGiRays, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphGiProbeStates, rhi::ResourceState::ShaderRead);
            Builder.WriteBuffer(F.RenderGraphGiDistance, rhi::ResourceState::StorageReadWrite);
        },
        [this, Push, ProbeCount](rhi::CommandList& PassCommand) {
            PassCommand.BindComputePipeline(Pipelines.GiDistanceBlendPipeline);
            PassCommand.PushComputeConstants(Pipelines.GiDistanceBlendPipeline, &Push, sizeof(Push), 0);
            PassCommand.Dispatch(1u, ProbeCount);
        }
    );
    Graph.AddPass(
        "GiRelocatePass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadBuffer(F.RenderGraphGlobals, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphGiVolumes, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphGiRays, rhi::ResourceState::ShaderRead);
            Builder.WriteBuffer(F.RenderGraphGiProbeStates, rhi::ResourceState::StorageReadWrite);
        },
        [this, Push, ProbeCount](rhi::CommandList& PassCommand) {
            PassCommand.BindComputePipeline(Pipelines.GiRelocatePipeline);
            PassCommand.PushComputeConstants(Pipelines.GiRelocatePipeline, &Push, sizeof(Push), 0);
            PassCommand.Dispatch((ProbeCount + 31u) / 32u);
        }
    );
    const auto AddAtlasPass = [&](const char* Name,
                                  RenderGraphBufferHandle Source,
                                  RenderGraphTextureHandle Target,
                                  rhi::GraphicsPipelineHandle Pipeline,
                                  u32 TexelsPerProbe,
                                  u32 Rows) {
        const u32 TileSize = TexelsPerProbe + 2u;
        const u32 Width = interop::GiAtlasProbesPerRow * TileSize;
        const u32 Height = Rows * TileSize;
        Graph.AddPass(
            Name,
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.ReadBuffer(F.RenderGraphGlobals, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(Source, rhi::ResourceState::ShaderRead);
                Builder.WriteColor(Target, true, core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});
            },
            [this, Push, Pipeline, Width, Height](rhi::CommandList& PassCommand) {
                PassCommand.SetViewportAndScissor(Width, Height, false);
                PassCommand.BindGraphicsPipeline(Pipeline);
                PassCommand.PushConstants(Pipeline, &Push, sizeof(Push), 0);
                PassCommand.Draw(3, 1, 0, 0);
                ++LastStats.DrawCalls;
            }
        );
    };
    AddAtlasPass(
        "GiIrradianceAtlasPass",
        F.RenderGraphGiIrradiance,
        F.RenderGraphGiIrradianceAtlas,
        Pipelines.GiIrradianceAtlasPipeline,
        interop::GiIrradianceTexels,
        ProbeGi.IrradianceAtlas.Rows
    );
    AddAtlasPass(
        "GiDistanceAtlasPass",
        F.RenderGraphGiDistance,
        F.RenderGraphGiDistanceAtlas,
        Pipelines.GiDistanceAtlasPipeline,
        interop::GiDistanceTexels,
        ProbeGi.DistanceAtlas.Rows
    );
    ProbeGi.Irradiance.State = rhi::ResourceState::ShaderRead;
    ProbeGi.Distance.State = rhi::ResourceState::ShaderRead;
    ProbeGi.ProbeStates.State = rhi::ResourceState::ShaderRead;
    ProbeGi.Rays.State = rhi::ResourceState::ShaderRead;
}

}  // namespace plana::render
