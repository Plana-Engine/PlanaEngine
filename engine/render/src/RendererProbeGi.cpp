#include "RendererState.h"

namespace plana::render {

namespace {

constexpr f32 GiHysteresis = 0.95f;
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

bool Renderer::ImplState::EnsureCharacterBottomLevel(u32 Slot, u32 IndexCount) {
    if (ProbeGi.CharacterIdentityIndexCapacity < IndexCount) {
        if (ProbeGi.CharacterIdentityIndices.IsValid()) {
            RhiDevice.WaitIdle();
            RhiDevice.DestroyBuffer(ProbeGi.CharacterIdentityIndices);
            for (ProbeGiState::CharacterBottomLevel& Entry : ProbeGi.CharacterBottomLevels) {
                if (Entry.BottomLevel.IsValid()) {
                    RhiDevice.DestroyAccelerationStructure(Entry.BottomLevel);
                }
                Entry.BottomLevel = {};
                Entry.IndexCount = 0;
            }
        }
        const u32 Capacity = std::max(IndexCount * 2u, 65536u);
        ProbeGi.CharacterIdentityIndices = RhiDevice.CreateBuffer(
            rhi::BufferDescription{
                .SizeBytes = static_cast<usize>(Capacity) * sizeof(u32),
                .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::ShaderDeviceAddress |
                    rhi::BufferUsage::AccelerationStructureInput,
                .Memory = rhi::MemoryUsage::CpuToGpu,
                .DebugName = "CharacterIdentityIndices",
            }
        );
        if (!ProbeGi.CharacterIdentityIndices.IsValid()) {
            ProbeGi.CharacterIdentityIndexCapacity = 0;
            return false;
        }
        if (void* Mapped = RhiDevice.MapBuffer(ProbeGi.CharacterIdentityIndices); Mapped != nullptr) {
            auto* Indices = static_cast<u32*>(Mapped);
            for (u32 Index = 0; Index < Capacity; ++Index) {
                Indices[Index] = Index;
            }
            RhiDevice.UnmapBuffer(ProbeGi.CharacterIdentityIndices);
        }
        ProbeGi.CharacterIdentityIndexCapacity = Capacity;
    }
    if (ProbeGi.CharacterBottomLevels.size() <= Slot) {
        ProbeGi.CharacterBottomLevels.resize(Slot + 1u);
    }
    ProbeGiState::CharacterBottomLevel& Entry = ProbeGi.CharacterBottomLevels[Slot];
    if (Entry.BottomLevel.IsValid() && Entry.IndexCount == IndexCount) {
        return true;
    }
    if (Entry.BottomLevel.IsValid() || Entry.Positions.IsValid()) {
        RhiDevice.WaitIdle();
    }
    if (Entry.BottomLevel.IsValid()) {
        RhiDevice.DestroyAccelerationStructure(Entry.BottomLevel);
        Entry.BottomLevel = {};
    }
    if (Entry.Positions.IsValid()) {
        RhiDevice.UnregisterBindlessStorageBuffer(Entry.PositionsBindless);
        RhiDevice.DestroyBuffer(Entry.Positions);
        Entry.Positions = {};
        Entry.PositionsBindless = rhi::Device::InvalidBindlessIndex;
    }
    Entry.Positions = RhiDevice.CreateBuffer(
        rhi::BufferDescription{
            .SizeBytes = static_cast<usize>(IndexCount) * sizeof(f32) * 3u,
            .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::ShaderDeviceAddress |
                rhi::BufferUsage::AccelerationStructureInput,
            .Memory = rhi::MemoryUsage::GpuOnly,
            .DebugName = "CharacterSkinnedPositions",
        }
    );
    if (!Entry.Positions.IsValid()) {
        return false;
    }
    Entry.PositionsBindless = RhiDevice.RegisterBindlessStorageBuffer(Entry.Positions);
    Entry.BottomLevel = RhiDevice.CreateBottomLevelAccelerationStructure(
        rhi::BottomLevelGeometryDescription{
            .VertexBuffer = Entry.Positions,
            .VertexOffsetBytes = 0,
            .VertexStrideBytes = sizeof(f32) * 3u,
            .VertexCount = IndexCount,
            .IndexBuffer = ProbeGi.CharacterIdentityIndices,
            .IndexOffsetBytes = 0,
            .IndexCount = IndexCount,
            .DebugName = "CharacterBottomLevel",
        }
    );
    Entry.IndexCount = Entry.BottomLevel.IsValid() ? IndexCount : 0u;
    return Entry.BottomLevel.IsValid();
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
    ProbeGi.Update = ScheduleGiProbeUpdates(TotalProbes, Settings.ProbesPerFrame, RenderedFrames);

    const usize ProbeCount = TotalProbes;
    const usize IrradianceTexels = static_cast<usize>(interop::GiIrradianceTexels) * interop::GiIrradianceTexels;
    const usize DistanceTexels = static_cast<usize>(interop::GiDistanceTexels) * interop::GiDistanceTexels;
    const usize Rays = static_cast<usize>(ProbeGi.Update.ProbeCount) * interop::GiRaysPerProbe;
    const usize VolumeBytes = ProbeGi.CpuVolumes.size() * sizeof(GpuGiVolume);
    if (!EnsureProbeGiBuffer(ProbeGi.Irradiance, ProbeCount * IrradianceTexels * sizeof(core::Vec4), "GiIrradiance") ||
        !EnsureProbeGiBuffer(ProbeGi.Distance, ProbeCount * DistanceTexels * sizeof(core::Vec2), "GiDistance") ||
        !EnsureProbeGiBuffer(ProbeGi.ProbeStates, ProbeCount * sizeof(core::Vec4), "GiProbeStates") ||
        !EnsureProbeGiBuffer(ProbeGi.Rays, std::max<usize>(Rays, 1u) * sizeof(core::Vec4), "GiRays") ||
        !ProbeGi.VolumeRing.Ensure(RhiDevice, VolumeBytes, "GiVolumes")) {
        return false;
    }
    ProbeGi.ResetProbes = ProbeGi.ResetProbes || ProbeGi.Irradiance.State == rhi::ResourceState::Undefined ||
        ProbeGi.Distance.State == rhi::ResourceState::Undefined ||
        ProbeGi.ProbeStates.State == rhi::ResourceState::Undefined;
    ProbeGi.VolumeRing.Upload(RhiDevice, F.RingSlot, ProbeGi.CpuVolumes.data(), VolumeBytes);

    if (AssetCache.GetGeometryRevision() != ProbeGi.GeometryRevision) {
        ReleaseProbeGiBottomLevels();
        ProbeGi.GeometryRevision = AssetCache.GetGeometryRevision();
    }
    ProbeGi.Instances.clear();
    ProbeGi.CharacterSkinJobs.clear();
    const bool TraceCharacters = ReadCharacterOcclusionMode() == CharacterOcclusionModeRayTraced &&
        Pipelines.CharacterSkinPipeline.IsValid() && Pipelines.ScreenOcclusionRtaoPipeline.IsValid();
    for (u32 InstanceIndex = 0; InstanceIndex < static_cast<u32>(F.CpuInstances.size()); ++InstanceIndex) {
        const GpuInstanceData& Instance = F.CpuInstances[InstanceIndex];
        constexpr u32 CharacterSkippedFlags = interop::InstanceFlagAlphaBlend | interop::InstanceFlagParticle;
        if (TraceCharacters && (Instance.Flags & interop::InstanceFlagHasSkinning) != 0u &&
            (Instance.Flags & CharacterSkippedFlags) == 0u && Instance.IndexCount > 0u) {
            const auto Slot = static_cast<u32>(ProbeGi.CharacterSkinJobs.size());
            if (EnsureCharacterBottomLevel(Slot, Instance.IndexCount)) {
                ProbeGi.CharacterSkinJobs.push_back({.InstanceIndex = InstanceIndex, .Slot = Slot});
                ProbeGi.Instances.push_back(
                    rhi::AccelerationStructureInstance{
                        .Transform = ToRowMajor3x4(Instance.CameraRelativeModel),
                        .CustomIndex = InstanceIndex,
                        .Mask = 0x02u,
                        .BottomLevel = ProbeGi.CharacterBottomLevels[Slot].BottomLevel,
                    }
                );
            }
            continue;
        }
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
                .Mask = 0x01u,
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
    Push.Hysteresis = GiHysteresis;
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
    }
    if (!ProbeGi.CharacterSkinJobs.empty()) {
        CharacterSkinPushConstants SkinPush{};
        SkinPush.GlobalsBindless = FrameBuffers.GlobalsBindless[F.RingSlot];
        SkinPush.InstanceBindless = FrameBuffers.InstanceBindless[F.RingSlot];
        SkinPush.IndexBindless = AssetCache.GetIndexBindlessIndex();
        SkinPush.VertexBindless = AssetCache.GetVertexBindlessIndex();
        Graph.AddPass(
            "CharacterSkinBottomLevelPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.ReadBuffer(F.RenderGraphGlobals, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(F.RenderGraphInstances, rhi::ResourceState::ShaderRead);
                Builder.MarkSideEffect();
            },
            [this, SkinPush](rhi::CommandList& PassCommand) {
                PassCommand.BindComputePipeline(Pipelines.CharacterSkinPipeline);
                for (const ProbeGiState::CharacterSkinJob& Job : ProbeGi.CharacterSkinJobs) {
                    const ProbeGiState::CharacterBottomLevel& Entry = ProbeGi.CharacterBottomLevels[Job.Slot];
                    CharacterSkinPushConstants JobPush = SkinPush;
                    JobPush.OutputBindless = Entry.PositionsBindless;
                    JobPush.InstanceIndex = Job.InstanceIndex;
                    JobPush.IndexCount = Entry.IndexCount;
                    PassCommand.PushComputeConstants(Pipelines.CharacterSkinPipeline, &JobPush, sizeof(JobPush), 0);
                    PassCommand.Dispatch((Entry.IndexCount + 63u) / 64u);
                }
                for (const ProbeGiState::CharacterSkinJob& Job : ProbeGi.CharacterSkinJobs) {
                    PassCommand.BuildBottomLevelAccelerationStructure(ProbeGi.CharacterBottomLevels[Job.Slot].BottomLevel);
                }
            }
        );
    }
    Graph.AddPass(
        "GiTracePass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadBuffer(F.RenderGraphGlobals, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphInstances, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphMaterials, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphGiVolumes, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphGiIrradiance, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphGiDistance, rhi::ResourceState::ShaderRead);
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
            PassCommand.Dispatch(interop::GiRaysPerProbe / 32u, ProbeCount);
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
    ProbeGi.Irradiance.State = rhi::ResourceState::ShaderRead;
    ProbeGi.Distance.State = rhi::ResourceState::ShaderRead;
    ProbeGi.ProbeStates.State = rhi::ResourceState::ShaderRead;
    ProbeGi.Rays.State = rhi::ResourceState::ShaderRead;
}

}  // namespace plana::render
